#include "network/session_internal.hpp"
#include "redstone/world/entity/entity.hpp"

namespace redstone::net {
void Session::acknowledge(int sequence) {
  if (sequence < 0)
    throw ProtocolError("negative prediction sequence");
  Writer out;
  out.varInt(sequence);
  send("block_changed_ack", out);
}
void Session::creativeSlot(Reader &in) {
  const int slot = in.i16(), count = in.varInt();
  ItemStack item;
  if (count < 0 || count > 64)
    throw ProtocolError("invalid stack count");
  if (count > 0) {
    item = itemStack(data_.registry.itemName(in.varInt()), count);
    const int added = in.varInt(), removed = in.varInt();
    if (added < 0 || removed < 0 || added > 256 || removed > 256)
      throw ProtocolError("invalid components");
    ItemComponentData compData;
    bool hasUnsupportedComponent = (removed > 0);
    for (int i = 0; i < added; ++i) {
      const int compId = in.varInt();
      int size = in.varInt();
      if (size < 0)
        throw ProtocolError("invalid component size");
      auto rawBytes = in.raw(size);
      // Decode 26.1 DataComponents IDs (DataComponents.java):
      // 1=max_stack_size (VarInt), 2=max_damage (VarInt), 3=damage (VarInt),
      // 4=unbreakable (Unit), 6=custom_name (Component NBT),
      // 19=repair_cost (VarInt), 44=dyed_color (i32), 51=potion_contents.
      try {
        Reader cr{rawBytes};
        if (compId == 1) {
          compData.maxStackSize = std::clamp(cr.varInt(), 1, 99);
          if (!cr.empty())
            hasUnsupportedComponent = true;
        } else if (compId == 2) {
          compData.maxDamage = std::max(0, cr.varInt());
          if (!cr.empty())
            hasUnsupportedComponent = true;
        } else if (compId == 3) {
          compData.damage = std::max(0, cr.varInt());
          if (!cr.empty())
            hasUnsupportedComponent = true;
        } else if (compId == 4) {
          if (!cr.empty())
            hasUnsupportedComponent = true;
          else
            compData.unbreakable = true;
        } else if (compId == 6) {
          const std::uint8_t tagType = cr.u8();
          if (tagType == 8) {
            const std::uint16_t len = static_cast<std::uint16_t>(cr.i16());
            const auto strBytes = cr.raw(len);
            compData.customName = std::string(
                reinterpret_cast<const char *>(strBytes.data()),
                strBytes.size());
            if (!cr.empty())
              hasUnsupportedComponent = true;
          } else if (tagType == 10) {
            const auto rest = cr.raw(cr.remaining());
            Bytes wrapped;
            wrapped.reserve(rest.size() + 3);
            wrapped.push_back(10);
            wrapped.push_back(0);
            wrapped.push_back(0);
            wrapped.insert(wrapped.end(), rest.begin(), rest.end());
            const nbt::Tag root = nbt::parse(wrapped);
            const nbt::Tag *textTag = root.get("text");
            if (textTag && textTag->type == 8 && root.compound.size() == 1)
              compData.customName = textTag->text;
            else
              hasUnsupportedComponent = true;
          } else {
            hasUnsupportedComponent = true;
          }
        } else if (compId == 19) {
          compData.repairCost = std::max(0, cr.varInt());
          if (!cr.empty())
            hasUnsupportedComponent = true;
        } else if (compId == 44) {
          compData.dyedColor = static_cast<std::uint32_t>(cr.i32());
          if (!cr.empty())
            hasUnsupportedComponent = true;
        } else if (compId == 51) {
          const bool hasPotion = cr.bool_();
          if (hasPotion) {
            const int potId = cr.varInt();
            if (const PotionDef *def = potionByRegistryId(potId))
              compData.potionId = std::string(def->name);
            else
              hasUnsupportedComponent = true;
          }
          const bool hasCustomColor = cr.bool_();
          if (hasCustomColor) {
            (void)cr.i32();
            hasUnsupportedComponent = true;
          }
          const int customEffectCount = cr.varInt();
          if (customEffectCount != 0) {
            hasUnsupportedComponent = true;
          } else {
            const bool hasCustomName = cr.bool_();
            if (hasCustomName) {
              (void)cr.string();
              hasUnsupportedComponent = true;
            }
          }
          if (!cr.empty())
            hasUnsupportedComponent = true;
        } else {
          hasUnsupportedComponent = true;
        }
      } catch (...) {
        hasUnsupportedComponent = true;
      }
    }
    for (int i = 0; i < removed; ++i)
      (void)in.varInt();
    if (!compData.empty())
      item = withItemComponents(std::move(item), std::move(compData));
    const Item *itemDef = item.item();
    if (hasUnsupportedComponent || !itemDef || !isCreativeItemSupported(*itemDef)) {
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
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, item.id, item.count);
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
    if (s.empty() || !isArrow(s.id))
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

void Session::playerAction(Reader &in) {
  const int action = in.varInt();
  const Pos p = in.position();
  const int face = in.u8(), sequence = in.varInt();
  if (face > 5 || action < 0 || sequence < 0 || !in.empty())
    throw ProtocolError("invalid action");
  if (action <= 2) {
    const bool creative = !playerEntity_ || playerEntity_->creative;
    const bool spectator = playerEntity_ && playerEntity_->spectator;
    const bool survival = !creative && !spectator;
    if (canInteract(p) && !spectator &&
        (action == 0 || (survival && action == 2))) {
      const auto old = world_->getBlock(p);
      // Capture block entity before removal so shulker box / decorated pot
      // loot can inspect its stored components (ServerLevel / Block.java).
      const auto capturedBe = survival ? world_->getBlockEntity(p) : nullptr;
      // Creative destruction has no drops, including the counterpart base of
      // a piston head. Keep setBlock's normal update/removal paths.
      old.block().playerWillDestroy(*world_, p, old, creative);
      // ServerPlayerGameMode.destroyBlock -> Level.removeBlock(pos, false):
      // creative breaking keeps the water of a waterlogged host.
      const bool removed = world_->removeBlock(p);
      if (survival && removed && !old.isAir()) {
        ItemStack held = inventory_[selectedSlot_];
        if (held.empty() && playerEntity_)
          held = playerEntity_->getItemBySlot(EquipmentSlot::MainHand);
        if (blockCanHarvestWithTool(old, held)) {
          BlockLootOptions opts;
          opts.tool = &held;
          opts.breaker = playerEntity_.get();
          opts.blockEntity = capturedBe.get();
          world_->dropBlockLoot(p, old, opts);
        }
        if (isGuardedByPiglins(old)) {
          PiglinAi::angerNearbyPiglins(*world_, *playerEntity_, true);
        }
      }
    }
    sendBlockUpdate(p);
    acknowledge(sequence);
  } else if (action == 5) {
    if (activeUse_) {
      const ActiveItemUse active = *activeUse_;
      activeUse_.reset();
      if (!teleportPending_ && active.handSlot >= 0 &&
          active.handSlot < static_cast<int>(inventory_.size())) {
        ItemStack held = inventory_[active.handSlot];
        if (!held.empty() && held.id == active.itemId) {
          const int useTicks = static_cast<int>(
              std::max<std::int64_t>(0, world_->gameTime() - active.startTick));
          ItemUseParams params;
          params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
          params.yaw = yaw_;
          params.pitch = pitch_;
          params.creative = !playerEntity_ || playerEntity_->creative;
          params.sneaking = sneaking_;
          params.reach = 5.0;
          params.player = playerEntity_.get();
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
    }
  } else if (action == 6) {
    activeUse_.reset();
    const auto held = inventory_[selectedSlot_];
    setSlot(selectedSlot_, inventory_[40]);
    setSlot(40, held);
  } else if (action == 3 || action == 4) {
    if (activeUse_ && activeUse_->handSlot == selectedSlot_)
      activeUse_.reset();
    auto item = inventory_[selectedSlot_];
    if (!item.empty() && !teleportPending_ &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                             chunkCoord(position_.z))) {
      int count = action == 3 ? item.count : 1;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, item.id, count);
      item.count -= count;
      setSlot(selectedSlot_, item);
    }
  } else if (diagnostic)
    diagnostic("TODO: unsupported player action");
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
      canReplaceForPlacement(old, held, hitY, face, true);
  const Pos target = clickedReplaceable ? clicked : clicked.relative(face);
  const bool creativeMode = !playerEntity_ || playerEntity_->creative;
  const auto tryItemUseOn = [&](Pos usePos) -> bool {
    if (held.empty() || !canInteract(usePos))
      return false;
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
    if (!res.consumesAction())
      return false;
    if (updatedHeld != held) {
      setSlot(handSlot, std::move(updatedHeld));
    }
    for (Pos p : res.updatedBlocks)
      sendBlockUpdate(p);
    return true;
  };
  bool blockConsumed = false;
  if (canInteract(clicked) && !sneaking_) {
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
    useCtx.userData = this;
    useCtx.openContainer = [](void *ud, Pos p, const BlockState &s) {
      static_cast<Session *>(ud)->openContainerScreen(p, s);
    };
    useCtx.sleepInBed = [](void *ud, Pos p) {
      auto *self = static_cast<Session *>(ud);
      if (self->playerEntity_)
        (void)self->playerEntity_->sleepInBedAt(*self->world_, p);
    };
    blockConsumed = old.block().useItemOn(*world_, clicked, old, useCtx) ||
                    old.block().useWithoutItem(*world_, clicked, old, useCtx);
  }
  if (blockConsumed) {
    // Handled via Block::useItemOn / Block::useWithoutItem.
  } else if (canInteract(clicked) && tryItemUseOn(clicked)) {
    // Handled via 26.1 Item::useOn (Axe, Shovel, Hoe, Honeycomb, FlintAndSteel,
    // FireCharge, BoneMeal, Minecart, ArmorStand, ItemFrame, EndCrystal,
    // SolidBucket).
  } else if (canInteract(clicked) && !held.empty() && isBucketItem(held.id)) {
    // BucketItem uses server-side raycast on use_item, not block placement.
  } else if (canInteract(clicked) && canInteract(target) && !held.empty() &&
             canReplaceForPlacement(world_->getBlock(target), held, hitY, face,
                                    clickedReplaceable)) {
    const std::string placeBlockId(placementBlockNameForItem(held.id));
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
      const Block &placeBlock = blockByName(placeBlockId);
      auto placedState = placeBlock.getStateForPlacement(*world_, placeCtx);
      bool valid = placedState.has_value() &&
                   placedState->block().canSurvive(*world_, target, *placedState);
      if (valid) {
        BlockState state = *placedState;
        const bool selfSpectator = playerEntity_ && playerEntity_->isSpectator();
        const Aabb player{position_.x - .3,  position_.y,
                          position_.z - .3,  position_.x + .3,
                          position_.y + 1.8, position_.z + .3};
        for (const auto &box : collisionShape(*world_, target, state)) {
          const Aabb placed{target.x + box.x0 / 16, target.y + box.y0 / 16,
                            target.z + box.z0 / 16, target.x + box.x1 / 16,
                            target.y + box.y1 / 16, target.z + box.z1 / 16};
          if (!selfSpectator && placed.intersects(player))
            valid = false;
          // CollisionGetter.isUnobstructed / EntityGetter.isUnobstructed (EntityGetter.java:33-48)
          for (Entity *entity : world_->entitiesIn(placed))
            if (entity && !entity->isRemoved() && entity->blocksBuilding &&
                !entity->isSpectator() && placed.intersects(entity->boundingBox()))
              valid = false;
        }
        if (valid && !isAirState(state)) {
          state = applyItemBlockStateComponent(held, state);
          world_->setBlock(target, state, 11);
          state.block().setPlacedBy(*world_, target, state);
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
    } else if (diagnostic)
      diagnostic("TODO: unsupported placement item");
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
    ItemUseParams params;
    params.eyePos = position_ + Vec3{0, sneaking_ ? 1.27 : 1.62, 0};
    params.yaw = yaw_;
    params.pitch = pitch_;
    params.creative = !playerEntity_ || playerEntity_->creative;
    params.sneaking = sneaking_;
    params.reach = 5.0;
    params.player = playerEntity_.get();
    params.canVisitBlock = [&](Pos p) {
      return world_->isLoaded(p) && hasChunk(p);
    };
    params.canInteract = [&](Pos p) { return canInteract(p); };
    params.creativeGiveItem = [&](const ItemStack &filled) {
      bool present = inventory_[40].id == filled.id;
      for (int i = 0; i <= 35 && !present; ++i)
        present = inventory_[i].id == filled.id;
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
      if (res.outcome == InteractionOutcome::Consume) {
        const Item *heldDef = held.item();
        if (heldDef &&
            (heldDef->behavior() == ItemBehaviorKind::Bow ||
             heldDef->behavior() == ItemBehaviorKind::Trident ||
             (heldDef->behavior() == ItemBehaviorKind::Crossbow &&
              (!held.components ||
               held.components->chargedProjectiles.empty())))) {
          activeUse_ = ActiveItemUse{handSlot, world_->gameTime(), held.id};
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

namespace {
void skipHashedStack(Reader &in) {
  if (!in.bool_())
    return;
  (void)in.varInt(); // item id
  (void)in.varInt(); // count
  const int added = in.varInt();
  if (added < 0 || added > 256)
    throw ProtocolError("invalid hashed stack components");
  for (int i = 0; i < added; ++i) {
    (void)in.varInt();
    (void)in.i32();
  }
  const int removed = in.varInt();
  if (removed < 0 || removed > 256)
    throw ProtocolError("invalid hashed stack removals");
  for (int i = 0; i < removed; ++i)
    (void)in.varInt();
}

std::uint64_t viewModSignature(const ResolvedContainerView &view) {
  const std::uint64_t a = view.first ? view.first->modCount : 0;
  const std::uint64_t b = view.second ? view.second->modCount : 0;
  return a ^ (b * 0x9e3779b97f4a7c15ull);
}
} // namespace

void Session::sendContainerContent() {
  if (!openContainer_ || phase_ != Phase::Play)
    return;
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
  openContainer_ = std::move(opened);

  containerUpdateOpenCount(*world_, pos, state, +1);
  if (playerEntity_ && !playerEntity_->creative && !playerEntity_->spectator &&
      isGuardedByPiglins(state)) {
    PiglinAi::angerNearbyPiglins(*world_, *playerEntity_, false);
  }

  Writer openOut;
  openOut.varInt(cid);
  openOut.varInt(menuId);
  nbtText(openOut, std::string(desc.menuTitle(slotCount)));
  send("open_screen", std::move(openOut));
  sendContainerContent();
}

void Session::closeOpenContainer(bool sendPacket) {
  if (!openContainer_)
    return;
  const int cid = openContainer_->containerId;
  const Pos pos = openContainer_->pos;
  openContainer_.reset();
  carriedItem_ = {};
  if (world_->isLoaded(pos)) {
    const BlockState state = world_->getBlock(pos);
    if (isContainerBlockEntityType(blockEntityTypeForBlock(state)))
      containerUpdateOpenCount(*world_, pos, state, -1);
  }
  if (sendPacket && phase_ == Phase::Play) {
    Writer out;
    out.varInt(cid);
    send("container_close", std::move(out));
  }
  // Sync player hotbar/main inventory after closing a container menu.
  for (int i = 0; i <= 35; ++i)
    setSlot(i, inventory_[i]);
}

void Session::syncOpenContainer() {
  if (!openContainer_ || phase_ != Phase::Play)
    return;
  if (!world_->isLoaded(openContainer_->pos) || !hasChunk(openContainer_->pos)) {
    closeOpenContainer(true);
    return;
  }
  const BlockState state = world_->getBlock(openContainer_->pos);
  const BlockEntityType beType = blockEntityTypeForBlock(state);
  if (!isContainerBlockEntityType(beType) || beType != openContainer_->type) {
    closeOpenContainer(true);
    return;
  }
  const ResolvedContainerView view =
      resolveContainerView(*world_, openContainer_->pos, false);
  if (!view.valid() || view.size() != openContainer_->slotCount) {
    closeOpenContainer(true);
    return;
  }
  const std::uint64_t sig = viewModSignature(view);
  if (sig != openContainer_->lastSeenModCount) {
    ++openContainer_->stateId;
    sendContainerContent();
  }
}

void Session::containerClose(Reader &in) {
  const int cid = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container_close");
  if (openContainer_ && cid == openContainer_->containerId)
    closeOpenContainer(false);
}

void Session::containerClick(Reader &in) {
  const int cid = in.varInt();
  (void)in.varInt(); // stateId
  const int slotNum = in.i16();
  const int buttonNum = static_cast<int>(static_cast<std::int8_t>(in.u8()));
  const int input = in.varInt();
  const int changedCount = in.varInt();
  if (changedCount < 0 || changedCount > 128)
    throw ProtocolError("invalid container_click slot count");
  for (int i = 0; i < changedCount; ++i) {
    (void)in.i16();
    skipHashedStack(in);
  }
  skipHashedStack(in); // carried item
  if (!in.empty())
    throw ProtocolError("trailing container_click data");

  if (!openContainer_ || cid != openContainer_->containerId)
    return;
  if (!world_->isLoaded(openContainer_->pos)) {
    closeOpenContainer(true);
    return;
  }
  ResolvedContainerView view =
      resolveContainerView(*world_, openContainer_->pos, false);
  if (!view.valid() || view.size() != openContainer_->slotCount) {
    closeOpenContainer(true);
    return;
  }

  const int n = openContainer_->slotCount;
  const int totalSlots = n + 36;
  bool containerMutated = false;

  auto getMenuSlot = [&](int menuSlot) -> ItemStack {
    if (menuSlot >= 0 && menuSlot < n)
      return view.getItem(menuSlot);
    if (menuSlot >= n && menuSlot < n + 27)
      return inventory_[9 + (menuSlot - n)];
    if (menuSlot >= n + 27 && menuSlot < totalSlots)
      return inventory_[menuSlot - (n + 27)];
    return {};
  };
  auto setMenuSlot = [&](int menuSlot, const ItemStack &val) {
    if (menuSlot >= 0 && menuSlot < n) {
      view.setItem(*world_, menuSlot, val);
      containerMutated = true;
    } else if (menuSlot >= n && menuSlot < n + 27) {
      inventory_[9 + (menuSlot - n)] = val;
    } else if (menuSlot >= n + 27 && menuSlot < totalSlots) {
      inventory_[menuSlot - (n + 27)] = val;
    }
  };
  auto canMerge = [](const ItemStack &a, const ItemStack &b) {
    return !a.empty() && !b.empty() && a.id == b.id &&
           a.count < a.maxStackSize();
  };
  auto insertRange = [&](ItemStack &moving, int startSlot, int endExclusive) {
    for (int s = startSlot; s < endExclusive && !moving.empty(); ++s) {
      ItemStack cur = getMenuSlot(s);
      if (canMerge(cur, moving)) {
        const int add = std::min(moving.count, cur.maxStackSize() - cur.count);
        if (add > 0) {
          cur.count += add;
          moving.count -= add;
          if (moving.count <= 0)
            moving = {};
          setMenuSlot(s, cur);
        }
      }
    }
    for (int s = startSlot; s < endExclusive && !moving.empty(); ++s) {
      if (getMenuSlot(s).empty()) {
        setMenuSlot(s, moving);
        moving = {};
      }
    }
  };

  if (input == 0) { // PICKUP
    if (slotNum == -999 && !carriedItem_.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                             chunkCoord(position_.z))) {
      const int dropCount = (buttonNum == 0) ? carriedItem_.count : 1;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, carriedItem_.id,
                         dropCount);
      carriedItem_.count -= dropCount;
      if (carriedItem_.count <= 0)
        carriedItem_ = {};
    } else if (slotNum >= 0 && slotNum < totalSlots) {
      ItemStack slotStack = getMenuSlot(slotNum);
      if (buttonNum == 0) {
        if (carriedItem_.empty()) {
          carriedItem_ = slotStack;
          setMenuSlot(slotNum, {});
        } else if (slotStack.empty()) {
          setMenuSlot(slotNum, carriedItem_);
          carriedItem_ = {};
        } else if (canMerge(slotStack, carriedItem_)) {
          const int add =
              std::min(carriedItem_.count,
                       slotStack.maxStackSize() - slotStack.count);
          slotStack.count += add;
          carriedItem_.count -= add;
          if (carriedItem_.count <= 0)
            carriedItem_ = {};
          setMenuSlot(slotNum, slotStack);
        } else {
          setMenuSlot(slotNum, carriedItem_);
          carriedItem_ = slotStack;
        }
      } else if (buttonNum == 1) {
        if (carriedItem_.empty() && !slotStack.empty()) {
          const int take = (slotStack.count + 1) / 2;
          carriedItem_ = itemStack(slotStack.id, take);
          slotStack.count -= take;
          setMenuSlot(slotNum, slotStack.count > 0 ? slotStack : ItemStack{});
        } else if (!carriedItem_.empty()) {
          if (slotStack.empty()) {
            setMenuSlot(slotNum, itemStack(carriedItem_.id, 1));
            if (--carriedItem_.count <= 0)
              carriedItem_ = {};
          } else if (canMerge(slotStack, carriedItem_)) {
            slotStack.count += 1;
            setMenuSlot(slotNum, slotStack);
            if (--carriedItem_.count <= 0)
              carriedItem_ = {};
          } else {
            setMenuSlot(slotNum, carriedItem_);
            carriedItem_ = slotStack;
          }
        }
      }
    }
  } else if (input == 1 && slotNum >= 0 && slotNum < totalSlots) { // QUICK_MOVE
    ItemStack moving = getMenuSlot(slotNum);
    if (!moving.empty()) {
      if (slotNum < n) {
        insertRange(moving, n, totalSlots);
      } else {
        insertRange(moving, 0, n);
      }
      setMenuSlot(slotNum, moving);
    }
  } else if (input == 2 && slotNum >= 0 && slotNum < totalSlots) { // SWAP
    const int invIdx =
        (buttonNum >= 0 && buttonNum <= 8)
            ? buttonNum
            : (buttonNum == 40 ? 40 : -1);
    if (invIdx >= 0) {
      ItemStack a = getMenuSlot(slotNum);
      ItemStack b = inventory_[invIdx];
      inventory_[invIdx] = a;
      setMenuSlot(slotNum, b);
    }
  } else if (input == 3 && slotNum >= 0 && slotNum < totalSlots &&
             carriedItem_.empty()) { // CLONE
    ItemStack s = getMenuSlot(slotNum);
    if (!s.empty())
      carriedItem_ = itemStack(s.id, s.maxStackSize());
  } else if (input == 4 && slotNum >= 0 && slotNum < totalSlots &&
             carriedItem_.empty()) { // THROW
    ItemStack s = getMenuSlot(slotNum);
    if (!s.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                             chunkCoord(position_.z))) {
      const int dropCount = (buttonNum == 1) ? s.count : 1;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, s.id, dropCount);
      s.count -= dropCount;
      setMenuSlot(slotNum, s.count > 0 ? s : ItemStack{});
    }
  } else if (input == 5) { // QUICK_CRAFT
    const int header = buttonNum & 3;
    if (header == 0) {
      openContainer_->quickCraftMode = 1;
      openContainer_->quickCraftEvent = (buttonNum >> 2) & 3;
      openContainer_->quickCraftSlots.clear();
    } else if (header == 1 && openContainer_->quickCraftMode == 1 &&
               slotNum >= 0 && slotNum < totalSlots) {
      if (std::find(openContainer_->quickCraftSlots.begin(),
                    openContainer_->quickCraftSlots.end(),
                    slotNum) == openContainer_->quickCraftSlots.end())
        openContainer_->quickCraftSlots.push_back(slotNum);
    } else if (header == 2 && openContainer_->quickCraftMode == 1) {
      if (!carriedItem_.empty() && !openContainer_->quickCraftSlots.empty()) {
        std::vector<int> eligible;
        for (int s : openContainer_->quickCraftSlots) {
          ItemStack cur = getMenuSlot(s);
          if (cur.empty() || canMerge(cur, carriedItem_))
            eligible.push_back(s);
        }
        if (!eligible.empty()) {
          const int count = static_cast<int>(eligible.size());
          for (int s : eligible) {
            if (carriedItem_.empty())
              break;
            int add = 0;
            if (openContainer_->quickCraftEvent == 0)
              add = std::max(1, carriedItem_.count / count);
            else if (openContainer_->quickCraftEvent == 1)
              add = 1;
            else
              add = carriedItem_.maxStackSize();
            ItemStack cur = getMenuSlot(s);
            const int cap = cur.empty() ? carriedItem_.maxStackSize()
                                        : cur.maxStackSize() - cur.count;
            const int place =
                openContainer_->quickCraftEvent == 2
                    ? cap
                    : std::min({add, cap, carriedItem_.count});
            if (place > 0) {
              setMenuSlot(s, itemStack(carriedItem_.id,
                                       (cur.empty() ? 0 : cur.count) + place));
              if (openContainer_->quickCraftEvent != 2)
                carriedItem_.count -= place;
            }
          }
          if (openContainer_->quickCraftEvent == 2 || carriedItem_.count <= 0)
            carriedItem_ = {};
        }
      }
      openContainer_->quickCraftMode = -1;
      openContainer_->quickCraftSlots.clear();
    }
  } else if (input == 6 && !carriedItem_.empty()) { // PICKUP_ALL
    for (int pass = 0; pass < 2; ++pass) {
      for (int s = 0;
           s < totalSlots && carriedItem_.count < carriedItem_.maxStackSize();
           ++s) {
        ItemStack cur = getMenuSlot(s);
        if (cur.empty() || cur.id != carriedItem_.id)
          continue;
        if (pass == 0 && cur.count == cur.maxStackSize())
          continue;
        const int take = std::min(cur.count,
                                  carriedItem_.maxStackSize() - carriedItem_.count);
        carriedItem_.count += take;
        cur.count -= take;
        setMenuSlot(s, cur.count > 0 ? cur : ItemStack{});
      }
    }
  }

  if (containerMutated)
    view.setChanged(*world_);
  syncHeldEquipment();
  ++openContainer_->stateId;
  sendContainerContent();
}
} // namespace redstone::net
