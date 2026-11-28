#include "network/session_internal.hpp"
#include "redstone/world/block/redstone.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob/monster.hpp"
#include "redstone/world/entity/mob/villager.hpp"
#include "redstone/world/entity/npc/merchant_offers.hpp"
#include "redstone/world/item/enchantment.hpp"
#include "redstone/world/item/potion_brewing.hpp"
#include "redstone/world/item/recipe.hpp"

namespace redstone::net {
void Session::acknowledge(int sequence) {
  if (sequence < 0)
    throw ProtocolError("negative prediction sequence");
  Writer out;
  out.varInt(sequence);
  send("block_changed_ack", out);
}
namespace {
bool readTextComponentString(Reader &cr, std::string &out) {
  const std::uint8_t tagType = cr.u8();
  if (tagType == 8) {
    const std::uint16_t len = static_cast<std::uint16_t>(cr.i16());
    const auto strBytes = cr.raw(len);
    out = std::string(reinterpret_cast<const char *>(strBytes.data()),
                      strBytes.size());
    return true;
  }
  if (tagType == 10) {
    const auto rest = cr.raw(cr.remaining());
    Bytes wrapped;
    wrapped.reserve(rest.size() + 3);
    wrapped.push_back(10);
    wrapped.push_back(0);
    wrapped.push_back(0);
    wrapped.insert(wrapped.end(), rest.begin(), rest.end());
    const nbt::Tag root = nbt::parse(wrapped);
    const nbt::Tag *textTag = root.get("text");
    if (textTag && textTag->type == 8 && root.compound.size() == 1) {
      out = textTag->text;
      return true;
    }
  }
  return false;
}

bool decodeComponentPatch(Reader &in, const Registry &registry, bool delimited,
                          ItemComponentData &compData,
                          bool &hasUnsupportedComponent, int depth = 0) {
  const int added = in.varInt();
  const int removed = in.varInt();
  if (added < 0 || removed < 0 || added > 256 || removed > 256 || depth > 4)
    throw ProtocolError("invalid components");
  if (removed > 0)
    hasUnsupportedComponent = true;

  auto decodeSingle = [&](int compId, Reader &cr) {
    if (compId == 1) {
      compData.maxStackSize = std::clamp(cr.varInt(), 1, 99);
    } else if (compId == 2) {
      compData.maxDamage = std::max(0, cr.varInt());
    } else if (compId == 3) {
      compData.damage = std::max(0, cr.varInt());
    } else if (compId == 4) {
      compData.unbreakable = true;
    } else if (compId == 6) {
      std::string text;
      if (readTextComponentString(cr, text))
        compData.customName = std::move(text);
      else
        hasUnsupportedComponent = true;
    } else if (compId == 9) {
      std::string text;
      if (readTextComponentString(cr, text))
        compData.itemName = std::move(text);
      else
        hasUnsupportedComponent = true;
    } else if (compId == 13 || compId == 42) {
      const int n = cr.varInt();
      if (n < 0 || n > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      auto &dst = (compId == 42) ? compData.storedEnchantments
                                 : compData.enchantments;
      for (int j = 0; j < n; ++j) {
        const int enchId = cr.varInt();
        const int lvl = cr.varInt();
        const std::string enchName = registry.enchantmentName(enchId);
        if (enchName.empty() || lvl < 0 || lvl > 255) {
          hasUnsupportedComponent = true;
        } else if (lvl > 0) {
          dst[enchName] = lvl;
        }
      }
    } else if (compId == 19) {
      compData.repairCost = std::max(0, cr.varInt());
    } else if (compId == 44) {
      compData.dyedColor = static_cast<std::uint32_t>(cr.i32());
    } else if (compId == 49) {
      const int n = cr.varInt();
      if (n < 0 || n > 64) {
        hasUnsupportedComponent = true;
        return;
      }
      for (int j = 0; j < n; ++j) {
        const int subItemId = cr.varInt();
        const int subCount = cr.varInt();
        if (subCount <= 0 || subCount > 99) {
          hasUnsupportedComponent = true;
          return;
        }
        ItemStack sub = itemStack(registry.itemName(subItemId), subCount);
        ItemComponentData subComp;
        bool subUnsup = false;
        decodeComponentPatch(cr, registry, false, subComp, subUnsup, depth + 1);
        if (subUnsup)
          hasUnsupportedComponent = true;
        if (!subComp.empty())
          sub = withItemComponents(std::move(sub), std::move(subComp));
        compData.chargedProjectiles.push_back(std::move(sub));
      }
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
      if (hasCustomColor)
        compData.potionCustomColor = cr.i32();
      const int customEffectCount = cr.varInt();
      if (customEffectCount < 0 || customEffectCount > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      auto readDetails = [&](MobEffectId eid, int hiddenDepth,
                             auto &self) -> std::optional<MobEffectInstance> {
        if (hiddenDepth > 8) {
          hasUnsupportedComponent = true;
          return std::nullopt;
        }
        const int amp = std::clamp(cr.varInt(), 0, 255);
        const int dur = cr.varInt();
        const bool amb = cr.bool_();
        const bool vis = cr.bool_();
        const bool icon = cr.bool_();
        MobEffectInstance inst(eid, dur, amp, amb, vis, icon);
        if (cr.bool_()) {
          auto nested = self(eid, hiddenDepth + 1, self);
          if (!nested)
            return std::nullopt;
          inst.hiddenEffect = std::make_unique<MobEffectInstance>(*nested);
        }
        return inst;
      };
      for (int j = 0; j < customEffectCount; ++j) {
        const int effId = cr.varInt();
        const auto eid = mobEffectByRegistryId(effId);
        if (!eid) {
          hasUnsupportedComponent = true;
          return;
        }
        auto inst = readDetails(*eid, 0, readDetails);
        if (!inst)
          return;
        compData.potionCustomEffects.push_back(std::move(*inst));
      }
      const bool hasCustomName = cr.bool_();
      if (hasCustomName)
        compData.potionCustomName = cr.string();
    } else if (compId == 75) {
      const int n = cr.varInt();
      if (n < 0 || n > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      compData.containerItems.resize(static_cast<std::size_t>(n));
      for (int j = 0; j < n; ++j) {
        if (!cr.bool_())
          continue;
        const int subItemId = cr.varInt();
        const int subCount = cr.varInt();
        if (subCount <= 0 || subCount > 99) {
          hasUnsupportedComponent = true;
          return;
        }
        ItemStack sub = itemStack(registry.itemName(subItemId), subCount);
        ItemComponentData subComp;
        bool subUnsup = false;
        decodeComponentPatch(cr, registry, false, subComp, subUnsup, depth + 1);
        if (subUnsup)
          hasUnsupportedComponent = true;
        if (!subComp.empty())
          sub = withItemComponents(std::move(sub), std::move(subComp));
        compData.containerItems[static_cast<std::size_t>(j)] = std::move(sub);
      }
    } else if (compId == 76) {
      const int n = cr.varInt();
      if (n < 0 || n > 256) {
        hasUnsupportedComponent = true;
        return;
      }
      for (int j = 0; j < n; ++j) {
        std::string k = cr.string();
        std::string v = cr.string();
        compData.blockState.emplace(std::move(k), std::move(v));
      }
    } else {
      hasUnsupportedComponent = true;
    }
  };

  for (int i = 0; i < added; ++i) {
    const int compId = in.varInt();
    if (delimited) {
      const int size = in.varInt();
      if (size < 0)
        throw ProtocolError("invalid component size");
      auto rawBytes = in.raw(size);
      try {
        Reader cr{rawBytes};
        decodeSingle(compId, cr);
        if (!cr.empty())
          hasUnsupportedComponent = true;
      } catch (...) {
        hasUnsupportedComponent = true;
      }
    } else {
      decodeSingle(compId, in);
      if (hasUnsupportedComponent)
        return false;
    }
  }
  for (int i = 0; i < removed; ++i)
    (void)in.varInt();
  return true;
}
} // namespace

void Session::creativeSlot(Reader &in) {
  const int slot = in.i16(), count = in.varInt();
  ItemStack item;
  if (count < 0 || count > 64)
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
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  if (!creativeMode)
    return;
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

    auto destroyProgress = [&](const BlockState &state,
                               const ItemStack &held) -> float {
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
          EnchantmentHelper::getEnchantmentLevel(*playerEntity_,
                                                 "minecraft:aqua_affinity") <= 0) {
        speed *= 0.2f;
      }
      if (playerEntity_ && !playerEntity_->onGround)
        speed /= 5.0f;
      // TODO(Batch1): Haste, Mining Fatigue, and BlockBreakSpeed attribute
      // modifiers once those effects/attributes exist.
      const int modifier = blockCanHarvestWithTool(state, held) ? 30 : 100;
      return speed / hardness / static_cast<float>(modifier);
    };

    auto destroyBlockNow = [&](Pos targetPos, const BlockState &old) {
      // Capture block entity before removal so shulker box / decorated pot
      // loot can inspect its stored components (ServerLevel / Block.java).
      const auto capturedBe = survival ? world_->getBlockEntity(targetPos)
                                       : nullptr;
      // Creative destruction has no drops, including the counterpart base of
      // a piston head. Keep setBlock's normal update/removal paths.
      old.block().playerWillDestroy(*world_, targetPos, old, creative);
      // ServerPlayerGameMode.destroyBlock -> Level.removeBlock(pos, false):
      // creative breaking keeps the water of a waterlogged host.
      const bool removed = world_->removeBlock(targetPos);
      if (survival && removed && !old.isAir()) {
        ItemStack held = currentHeld();
        if (blockCanHarvestWithTool(old, held)) {
          BlockLootOptions opts;
          opts.tool = &held;
          opts.breaker = playerEntity_.get();
          opts.blockEntity = capturedBe.get();
          world_->dropBlockLoot(targetPos, old, opts);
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
            damaged.hurtAndBreak(toolDamage, false, &world_->random);
            if (!inventory_[selectedSlot_].empty())
              setSlot(selectedSlot_, std::move(damaged));
            else if (playerEntity_)
              playerEntity_->setItemSlot(EquipmentSlot::MainHand,
                                         std::move(damaged));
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
          isDestroyingBlock_ = false;
          destroyBlockNow(p, old);
        } else {
          const float hardness = old.block().metadata().hardness;
          if (old.isAir() || hardness < 0.0f) {
            isDestroyingBlock_ = false;
          } else {
            const float progress = destroyProgress(old, currentHeld());
            if (progress >= 1.0f) {
              isDestroyingBlock_ = false;
              destroyBlockNow(p, old);
            } else {
              isDestroyingBlock_ = true;
              destroyPos_ = p;
              destroyStartTick_ = world_->gameTime();
            }
          }
        }
      } else if (action == 1) {
        isDestroyingBlock_ = false;
      } else if (action == 2 && survival && isDestroyingBlock_ &&
                 p == destroyPos_) {
        isDestroyingBlock_ = false;
        const float hardness = old.block().metadata().hardness;
        if (!old.isAir() && hardness >= 0.0f) {
          const std::int64_t elapsed = std::max<std::int64_t>(
              0, world_->gameTime() - destroyStartTick_);
          const float progress = destroyProgress(old, currentHeld());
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
    cancelActiveUse();
    const auto held = inventory_[selectedSlot_];
    setSlot(selectedSlot_, inventory_[40]);
    setSlot(40, held);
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
  bool itemUseFailed = false;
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
    if (res.outcome == InteractionOutcome::Fail)
      itemUseFailed = true;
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
  // ServerPlayerGameMode.useItemOn: sneaking only bypasses block interaction when
  // either hand holds an item.
  const bool suppressBlockUse =
      sneaking_ && (!inventory_[selectedSlot_].empty() || !inventory_[40].empty());
  if (canInteract(clicked) && !suppressBlockUse) {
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
      (void)self->trySleepInBed(p);
    };
    const bool usedItemOn = old.block().useItemOn(*world_, clicked, old, useCtx);
    if (usedItemOn && old.is(Blocks::COMPOSTER) && !creativeMode &&
        !held.empty()) {
      ItemStack nextHeld = held;
      --nextHeld.count;
      setSlot(handSlot,
              nextHeld.count > 0 ? std::move(nextHeld) : ItemStack{});
    }
    blockConsumed = usedItemOn ||
                    old.block().useWithoutItem(*world_, clicked, old, useCtx);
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
                !entity->isSpectator() && placed.intersects(entity->boundingBox()))
              valid = false;
        }
        if (valid && !isAirState(state)) {
          state = applyItemBlockStateComponent(held, state);
          world_->setBlock(target, state, 11);
          state.block().setPlacedBy(*world_, target, state);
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
                if (!cont->extraNbt) {
                  cont->extraNbt = std::make_unique<nbt::Tag>();
                  cont->extraNbt->type = 10;
                }
                nbt::Tag cn;
                cn.type = 8;
                cn.text = *held.components->customName;
                cont->extraNbt->compoundOrder.push_back("CustomName");
                cont->extraNbt->compound["CustomName"] = std::move(cn);
              }
              if (auto clIt = held.components->extraComponents.find(
                      "minecraft:container_loot");
                  clIt != held.components->extraComponents.end() &&
                  clIt->second.type == 10) {
                if (const nbt::Tag *lt = clIt->second.get("loot_table");
                    lt && lt->type == 8 && !lt->text.empty()) {
                  std::int64_t seed = 0;
                  if (const nbt::Tag *sd = clIt->second.get("seed");
                      sd && sd->type >= 1 && sd->type <= 4) {
                    seed = sd->number;
                  }
                  cont->setLootTable(lt->text, seed);
                }
              }
              cont->setChanged(*world_);
            }
          }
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
    const Item *heldDef = held.item();
    const bool isTimedConsumable =
        heldDef && (heldDef->isFood() || heldDef == &Items::POTION ||
                    heldDef == &Items::MILK_BUCKET);
    if (isTimedConsumable) {
      const bool onCooldown =
          playerEntity_ && playerEntity_->cooldowns.isOnCooldown(held.id);
      const bool creativeMode = !playerEntity_ || playerEntity_->creative;
      const bool needsFoodOrAlways =
          (heldDef == &Items::POTION || heldDef == &Items::MILK_BUCKET) ||
          !playerEntity_ || creativeMode || heldDef->canAlwaysEat() ||
          playerEntity_->foodData.needsFood();
      if (!onCooldown && needsFoodOrAlways) {
        const int useTicks =
            (heldDef->consumeSeconds() > 0.0f)
                ? static_cast<int>(std::lround(heldDef->consumeSeconds() * 20.0f))
                : 32;
        activeUse_ = ActiveItemUse{handSlot, world_->gameTime(), held.id,
                                   useTicks, true};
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
        if (heldDef &&
            (heldDef->behavior() == ItemBehaviorKind::Bow ||
             heldDef->behavior() == ItemBehaviorKind::Trident ||
             (heldDef->behavior() == ItemBehaviorKind::Crossbow &&
              (!held.components ||
               held.components->chargedProjectiles.empty())))) {
          activeUse_ = ActiveItemUse{handSlot, world_->gameTime(), held.id, 0,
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

bool isFurnaceType(BlockEntityType t) {
  return AbstractFurnaceBlockEntity::matchesType(t);
}

RecipeKind furnaceRecipeKind(BlockEntityType t) {
  if (t == BlockEntityType::BlastFurnace)
    return RecipeKind::Blasting;
  if (t == BlockEntityType::Smoker)
    return RecipeKind::Smoking;
  return RecipeKind::Smelting;
}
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
  if (force || furnace->litTimeRemaining != openContainer_->lastFurnaceLitTime) {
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
    opened.isEnchantmentMenu = true;
    opened.enchantmentSeed =
        playerEntity_ ? playerEntity_->enchantmentSeed
                      : static_cast<int>(world_->random.nextInt());
    openContainer_ = std::move(opened);
    Writer openOut;
    openOut.varInt(cid);
    openOut.varInt(13);
    nbtText(openOut, "Enchant");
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
  if (beType == BlockEntityType::BrewingStand)
    sendBrewingStandMenuData(true);
  else if (isFurnaceType(beType))
    sendFurnaceMenuData(true);
}

void Session::returnItemToInventory(ItemStack stack) {
  for (int i = 0; i <= 35 && !stack.empty(); ++i) {
    if (!inventory_[i].empty() && inventory_[i].isSameItemSameComponents(stack) &&
        inventory_[i].count < inventory_[i].maxStackSize()) {
      const int add =
          std::min(stack.count, inventory_[i].maxStackSize() - inventory_[i].count);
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
  if (!stack.empty() && world_->isChunkLoaded(chunkCoord(position_.x),
                                              chunkCoord(position_.z))) {
    world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(stack));
  }
}

void Session::updateCraftingOutput() {
  if (openContainer_ && openContainer_->isCraftingMenu) {
    std::span<const ItemStack> grid(openContainer_->craftingSlots.data() + 1, 9);
    auto match = defaultRecipeRegistry().matchCrafting(3, 3, grid);
    openContainer_->craftingSlots[0] =
        match ? std::move(match->result) : ItemStack{};
    return;
  }
  auto match = defaultRecipeRegistry().matchCrafting(2, 2, craftingGrid_);
  craftingOutput_ = match ? std::move(match->result) : ItemStack{};
}

void Session::sendPlayerInventoryContent() {
  if (phase_ != Phase::Play)
    return;
  updateCraftingOutput();
  Writer out;
  out.varInt(0);
  out.varInt(0);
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
      returnedCraftingSlots[static_cast<std::size_t>(i)] =
          std::move(openContainer_->craftingSlots[static_cast<std::size_t>(i + 1)]);
    }
  }
  openContainer_.reset();
  if (wasEnchantmentMenu) {
    for (ItemStack &s : returnedEnchantSlots) {
      if (!s.empty())
        returnItemToInventory(std::move(s));
    }
  }
  if (wasMerchantMenu) {
    if (merchant)
      merchant->setTradingPlayer(nullptr);
    for (ItemStack &s : returnedMerchantSlots) {
      if (!s.empty()) {
        if (!playerEntity_ || !playerEntity_->isAlive()) {
          if (world_->isChunkLoaded(chunkCoord(position_.x),
                                    chunkCoord(position_.z))) {
            world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(s));
          }
        } else {
          returnItemToInventory(std::move(s));
        }
      }
    }
  }
  if (wasCraftingMenu) {
    for (ItemStack &s : returnedCraftingSlots) {
      if (!s.empty()) {
        if (!playerEntity_ || !playerEntity_->isAlive()) {
          if (world_->isChunkLoaded(chunkCoord(position_.x),
                                    chunkCoord(position_.z))) {
            world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(s));
          }
        } else {
          returnItemToInventory(std::move(s));
        }
      }
    }
  }
  if (!carriedItem_.empty()) {
    returnItemToInventory(std::move(carriedItem_));
    carriedItem_ = {};
  }
  if (!wasEnchantmentMenu && !wasMerchantMenu && !wasCraftingMenu &&
      world_->isLoaded(pos)) {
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
    if (offerCount != openContainer_->lastMerchantOffersCount ||
        xp != openContainer_->lastMerchantXp ||
        level != openContainer_->lastMerchantLevel) {
      sendMerchantOffers(*merchant);
    }
    return;
  }
  if (!world_->isLoaded(openContainer_->pos) || !hasChunk(openContainer_->pos)) {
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
  if (openContainer_->type == BlockEntityType::BrewingStand)
    sendBrewingStandMenuData(false);
  else if (isFurnaceType(openContainer_->type))
    sendFurnaceMenuData(false);
}

void Session::containerClose(Reader &in) {
  const int cid = in.varInt();
  if (!in.empty())
    throw ProtocolError("invalid container_close");
  if (openContainer_ && cid == openContainer_->containerId) {
    closeOpenContainer(false);
  } else if (cid == 0 && !openContainer_) {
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
}

namespace {
bool canEquipInPlayerArmorSlot(int menuSlot, const ItemStack &st) {
  if (st.empty())
    return false;
  const Item *it = st.item();
  if (!it)
    return false;
  const EquipSlotKind eq = it->equipSlot();
  switch (menuSlot) {
  case 5:
    return eq == EquipSlotKind::Head || st.id == "minecraft:carved_pumpkin" ||
           it->behavior() == ItemBehaviorKind::PlayerHead;
  case 6:
    return eq == EquipSlotKind::Chest;
  case 7:
    return eq == EquipSlotKind::Legs;
  case 8:
    return eq == EquipSlotKind::Feet;
  default:
    return false;
  }
}

bool isShulkerBoxItem(const ItemStack &st) {
  const Item *it = st.item();
  if (!it || it->primaryBlockName().empty())
    return false;
  const Block *b = findBlockByName(it->primaryBlockName());
  return b && b->isShulkerBox();
}
} // namespace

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

  const bool isPlayerInv = (cid == 0 && !openContainer_);
  if (!isPlayerInv && (!openContainer_ || cid != openContainer_->containerId))
    return;

  const bool isEnchantmentMenu = !isPlayerInv && openContainer_->isEnchantmentMenu;
  const bool isMerchantMenu = !isPlayerInv && openContainer_->isMerchantMenu;
  const bool isCraftingMenu = !isPlayerInv && openContainer_->isCraftingMenu;
  ResolvedContainerView view;
  int externalCount = 0;
  if (!isPlayerInv) {
    if (isMerchantMenu) {
      AbstractVillager *merchant = findOpenMerchant();
      if (!merchant || !merchant->isAlive() || !playerEntity_ ||
          merchant->getTradingPlayer().get() != playerEntity_.get()) {
        closeOpenContainer(true);
        return;
      }
      externalCount = 3;
    } else if (!world_->isLoaded(openContainer_->pos)) {
      closeOpenContainer(true);
      return;
    } else if (isEnchantmentMenu) {
      if (!world_->getBlock(openContainer_->pos).is(Blocks::ENCHANTING_TABLE)) {
        closeOpenContainer(true);
        return;
      }
      externalCount = 2;
    } else if (isCraftingMenu) {
      if (!world_->getBlock(openContainer_->pos).is(Blocks::CRAFTING_TABLE)) {
        closeOpenContainer(true);
        return;
      }
      externalCount = 10;
    } else {
      view = resolveContainerView(*world_, openContainer_->pos, false);
      if (!view.valid() || view.size() != openContainer_->slotCount) {
        closeOpenContainer(true);
        return;
      }
      externalCount = openContainer_->slotCount;
    }
  }

  const int totalSlots = isPlayerInv ? 46 : (externalCount + 36);
  bool containerMutated = false;
  const bool creativeMode =
      playerEntity_ ? playerEntity_->creative : (gameMode_ == 1);
  int &qcMode = isPlayerInv ? invQuickCraftMode_ : openContainer_->quickCraftMode;
  int &qcEvent =
      isPlayerInv ? invQuickCraftEvent_ : openContainer_->quickCraftEvent;
  std::vector<int> &qcSlots =
      isPlayerInv ? invQuickCraftSlots_ : openContainer_->quickCraftSlots;

  auto getMenuSlot = [&](int menuSlot) -> ItemStack {
    if (isPlayerInv) {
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
    if (menuSlot >= 0 && menuSlot < externalCount) {
      if (isEnchantmentMenu)
        return openContainer_->transientSlots[static_cast<std::size_t>(menuSlot)];
      if (isMerchantMenu)
        return openContainer_->merchantSlots[static_cast<std::size_t>(menuSlot)];
      if (isCraftingMenu)
        return openContainer_->craftingSlots[static_cast<std::size_t>(menuSlot)];
      return view.getItem(menuSlot);
    }
    if (menuSlot >= externalCount && menuSlot < externalCount + 27)
      return inventory_[9 + (menuSlot - externalCount)];
    if (menuSlot >= externalCount + 27 && menuSlot < totalSlots)
      return inventory_[menuSlot - (externalCount + 27)];
    return {};
  };

  auto setMenuSlot = [&](int menuSlot, const ItemStack &val) {
    if (isPlayerInv) {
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
    if (menuSlot >= 0 && menuSlot < externalCount) {
      if (isEnchantmentMenu) {
        openContainer_->transientSlots[static_cast<std::size_t>(menuSlot)] = val;
      } else if (isMerchantMenu) {
        openContainer_->merchantSlots[static_cast<std::size_t>(menuSlot)] = val;
      } else if (isCraftingMenu) {
        if (menuSlot == 0)
          return;
        openContainer_->craftingSlots[static_cast<std::size_t>(menuSlot)] = val;
      } else {
        view.setItem(*world_, menuSlot, val);
      }
      containerMutated = true;
    } else if (menuSlot >= externalCount && menuSlot < externalCount + 27) {
      inventory_[9 + (menuSlot - externalCount)] = val;
    } else if (menuSlot >= externalCount + 27 && menuSlot < totalSlots) {
      inventory_[menuSlot - (externalCount + 27)] = val;
    }
  };

  auto canPlaceInMenuSlot = [&](int menuSlot, const ItemStack &st) -> bool {
    if (st.empty())
      return true;
    if (isPlayerInv) {
      if (menuSlot == 0)
        return false;
      if (menuSlot >= 5 && menuSlot <= 8)
        return canEquipInPlayerArmorSlot(menuSlot, st);
      return true;
    }
    if (isEnchantmentMenu) {
      if (menuSlot == 1)
        return st.id == "minecraft:lapis_lazuli";
      return true;
    }
    if (isMerchantMenu) {
      return menuSlot == 0 || menuSlot == 1;
    }
    if (isCraftingMenu) {
      return menuSlot != 0;
    }
    if (menuSlot >= 0 && menuSlot < externalCount &&
        openContainer_->type == BlockEntityType::ShulkerBox &&
        isShulkerBoxItem(st)) {
      return false;
    }
    if (menuSlot >= 0 && menuSlot < externalCount &&
        openContainer_->type == BlockEntityType::BrewingStand) {
      if (menuSlot == 3)
        return PotionBrewing::isIngredient(st);
      if (menuSlot == 4)
        return PotionBrewing::isBrewingFuel(st);
      return PotionBrewing::isContainer(st) ||
             st.id == "minecraft:glass_bottle";
    }
    if (menuSlot >= 0 && menuSlot < externalCount &&
        isFurnaceType(openContainer_->type)) {
      if (menuSlot == 2)
        return false;
      if (menuSlot == 1)
        return isFuelItem(st) || st.id == "minecraft:bucket";
      return true;
    }
    return true;
  };

  auto canTakeFromMenuSlot = [&](int menuSlot) -> bool {
    if (isPlayerInv && menuSlot >= 5 && menuSlot <= 8 && !creativeMode) {
      if (EnchantmentHelper::hasBindingCurse(getMenuSlot(menuSlot)))
        return false;
    }
    if (isMerchantMenu && menuSlot == 2) {
      return !openContainer_->merchantSlots[2].empty() &&
             openContainer_->activeMerchantOfferIdx.has_value();
    }
    if ((isPlayerInv || isCraftingMenu) && menuSlot == 0) {
      return !getMenuSlot(0).empty();
    }
    return true;
  };

  auto slotMaxStack = [&](int menuSlot, const ItemStack &st) -> int {
    if (isPlayerInv && menuSlot >= 5 && menuSlot <= 8)
      return 1;
    if (isEnchantmentMenu && menuSlot == 0)
      return 1;
    if (!isPlayerInv && !isEnchantmentMenu &&
        openContainer_->type == BlockEntityType::BrewingStand &&
        menuSlot >= 0 && menuSlot <= 2) {
      return 1;
    }
    return st.maxStackSize();
  };

  auto canMerge = [](const ItemStack &a, const ItemStack &b) {
    return !a.empty() && !b.empty() && a.isSameItemSameComponents(b) &&
           a.count < a.maxStackSize();
  };

  auto insertRange = [&](ItemStack &moving, int startSlot, int endExclusive) {
    for (int s = startSlot; s < endExclusive && !moving.empty(); ++s) {
      if (!canPlaceInMenuSlot(s, moving))
        continue;
      ItemStack cur = getMenuSlot(s);
      const int maxS = slotMaxStack(s, cur);
      if (!cur.empty() && cur.isSameItemSameComponents(moving) &&
          cur.count < maxS) {
        const int add = std::min(moving.count, maxS - cur.count);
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
      if (!canPlaceInMenuSlot(s, moving))
        continue;
      if (getMenuSlot(s).empty()) {
        const int maxS = slotMaxStack(s, moving);
        if (moving.count <= maxS) {
          setMenuSlot(s, moving);
          moving = {};
        } else {
          ItemStack part = moving;
          part.count = maxS;
          moving.count -= maxS;
          setMenuSlot(s, std::move(part));
        }
      }
    }
  };

  auto spaceForStackInRange = [&](const ItemStack &st, int startSlot,
                                  int endExclusive) -> int {
    if (st.empty())
      return 0;
    int room = 0;
    for (int s = startSlot; s < endExclusive; ++s) {
      const ItemStack cur = getMenuSlot(s);
      if (cur.empty()) {
        room += slotMaxStack(s, st);
      } else if (cur.isSameItemSameComponents(st)) {
        const int maxS = slotMaxStack(s, cur);
        if (cur.count < maxS)
          room += maxS - cur.count;
      }
    }
    return room;
  };

  auto insertRangeReverse = [&](ItemStack &moving, int startSlot, int endExclusive) {
    for (int s = endExclusive - 1; s >= startSlot && !moving.empty(); --s) {
      if (!canPlaceInMenuSlot(s, moving))
        continue;
      ItemStack cur = getMenuSlot(s);
      const int maxS = slotMaxStack(s, cur);
      if (!cur.empty() && cur.isSameItemSameComponents(moving) &&
          cur.count < maxS) {
        const int add = std::min(moving.count, maxS - cur.count);
        if (add > 0) {
          cur.count += add;
          moving.count -= add;
          if (moving.count <= 0)
            moving = {};
          setMenuSlot(s, cur);
        }
      }
    }
    for (int s = endExclusive - 1; s >= startSlot && !moving.empty(); --s) {
      if (!canPlaceInMenuSlot(s, moving))
        continue;
      if (getMenuSlot(s).empty()) {
        const int maxS = slotMaxStack(s, moving);
        if (moving.count <= maxS) {
          setMenuSlot(s, moving);
          moving = {};
        } else {
          ItemStack part = moving;
          part.count = maxS;
          moving.count -= maxS;
          setMenuSlot(s, std::move(part));
        }
      }
    }
  };

  auto performOneCraft = [&]() -> std::optional<ItemStack> {
    if (!isPlayerInv && !isCraftingMenu)
      return std::nullopt;
    std::span<ItemStack> grid =
        isCraftingMenu
            ? std::span<ItemStack>(openContainer_->craftingSlots.data() + 1, 9)
            : std::span<ItemStack>(craftingGrid_);
    auto match =
        isCraftingMenu
            ? defaultRecipeRegistry().matchCrafting(3, 3, grid)
            : defaultRecipeRegistry().matchCrafting(2, 2, grid);
    if (!match || match->result.empty())
      return std::nullopt;
    std::vector<ItemStack> rems = RecipeRegistry::remainingItemsForCrafting(
        grid, match->repairSpecial);
    for (std::size_t i = 0; i < grid.size(); ++i) {
      if (!grid[i].empty()) {
        --grid[i].count;
        if (grid[i].count <= 0)
          grid[i] = {};
      }
      if (i < rems.size() && !rems[i].empty()) {
        if (grid[i].empty()) {
          grid[i] = std::move(rems[i]);
        } else if (grid[i].isSameItemSameComponents(rems[i]) &&
                   grid[i].count + rems[i].count <=
                       slotMaxStack(static_cast<int>(i) + 1, grid[i])) {
          grid[i].count += rems[i].count;
        } else {
          returnItemToInventory(std::move(rems[i]));
        }
      }
    }
    if (isCraftingMenu)
      containerMutated = true;
    updateCraftingOutput();
    return match->result;
  };

  auto performOneMerchantTrade = [&]() -> std::optional<ItemStack> {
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
    if (!offer.take(s0, s1) && !offer.take(s1, s0))
      return std::nullopt;
    ItemStack out = offer.assemble();
    merchant->notifyTrade(*world_, offer, playerEntity_.get());
    return out;
  };

  const int furnaceSlot2Before =
      (!isPlayerInv && openContainer_ && isFurnaceType(openContainer_->type))
          ? (getMenuSlot(2).empty() ? 0 : getMenuSlot(2).count)
          : 0;

  if (input == 0) { // PICKUP
    if ((isPlayerInv || isCraftingMenu) && slotNum == 0 &&
        canTakeFromMenuSlot(0)) {
      const ItemStack preview = getMenuSlot(0);
      const bool canHold =
          carriedItem_.empty() ||
          (carriedItem_.isSameItemSameComponents(preview) &&
           carriedItem_.count + preview.count <= carriedItem_.maxStackSize());
      if ((buttonNum == 0 || buttonNum == 1) && canHold) {
        if (auto crafted = performOneCraft()) {
          if (carriedItem_.empty())
            carriedItem_ = std::move(*crafted);
          else
            carriedItem_.count += crafted->count;
        }
      }
    } else if (isMerchantMenu && slotNum == 2 && canTakeFromMenuSlot(2)) {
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
    } else if (slotNum == -999 && !carriedItem_.empty() &&
        world_->isChunkLoaded(chunkCoord(position_.x),
                             chunkCoord(position_.z))) {
      const int dropCount = (buttonNum == 0) ? carriedItem_.count : 1;
      ItemStack drop = carriedItem_;
      drop.count = dropCount;
      world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
      carriedItem_.count -= dropCount;
      if (carriedItem_.count <= 0)
        carriedItem_ = {};
    } else if (slotNum >= 0 && slotNum < totalSlots &&
               canTakeFromMenuSlot(slotNum)) {
      ItemStack slotStack = getMenuSlot(slotNum);
      if (buttonNum == 0) {
        if (carriedItem_.empty()) {
          if (!slotStack.empty()) {
            carriedItem_ = slotStack;
            setMenuSlot(slotNum, {});
          }
        } else if (slotStack.empty()) {
          if (canPlaceInMenuSlot(slotNum, carriedItem_)) {
            const int maxS = slotMaxStack(slotNum, carriedItem_);
            if (carriedItem_.count <= maxS) {
              setMenuSlot(slotNum, carriedItem_);
              carriedItem_ = {};
            } else {
              ItemStack part = carriedItem_;
              part.count = maxS;
              carriedItem_.count -= maxS;
              setMenuSlot(slotNum, std::move(part));
            }
          }
        } else if (canPlaceInMenuSlot(slotNum, carriedItem_) &&
                   slotStack.isSameItemSameComponents(carriedItem_) &&
                   slotStack.count < slotMaxStack(slotNum, slotStack)) {
          const int maxS = slotMaxStack(slotNum, slotStack);
          const int add = std::min(carriedItem_.count, maxS - slotStack.count);
          slotStack.count += add;
          carriedItem_.count -= add;
          if (carriedItem_.count <= 0)
            carriedItem_ = {};
          setMenuSlot(slotNum, slotStack);
        } else if (canPlaceInMenuSlot(slotNum, carriedItem_) &&
                   carriedItem_.count <= slotMaxStack(slotNum, carriedItem_)) {
          setMenuSlot(slotNum, carriedItem_);
          carriedItem_ = slotStack;
        }
      } else if (buttonNum == 1) {
        if (carriedItem_.empty() && !slotStack.empty()) {
          const int take = (slotStack.count + 1) / 2;
          ItemStack split = slotStack;
          split.count = take;
          carriedItem_ = std::move(split);
          slotStack.count -= take;
          setMenuSlot(slotNum, slotStack.count > 0 ? slotStack : ItemStack{});
        } else if (!carriedItem_.empty() &&
                   canPlaceInMenuSlot(slotNum, carriedItem_)) {
          if (slotStack.empty()) {
            ItemStack single = carriedItem_;
            single.count = 1;
            setMenuSlot(slotNum, std::move(single));
            if (--carriedItem_.count <= 0)
              carriedItem_ = {};
          } else if (slotStack.isSameItemSameComponents(carriedItem_) &&
                     slotStack.count < slotMaxStack(slotNum, slotStack)) {
            slotStack.count += 1;
            setMenuSlot(slotNum, slotStack);
            if (--carriedItem_.count <= 0)
              carriedItem_ = {};
          } else if (carriedItem_.count <= slotMaxStack(slotNum, carriedItem_)) {
            setMenuSlot(slotNum, carriedItem_);
            carriedItem_ = slotStack;
          }
        }
      }
    }
  } else if (input == 1 && slotNum >= 0 && slotNum < totalSlots &&
             canTakeFromMenuSlot(slotNum)) { // QUICK_MOVE
    ItemStack moving = getMenuSlot(slotNum);
    if (!moving.empty()) {
      if (isPlayerInv) {
        if (slotNum == 0) {
          std::optional<ItemStack> expected;
          while (canTakeFromMenuSlot(0)) {
            const ItemStack preview = getMenuSlot(0);
            if (expected && !preview.isSameItemSameComponents(*expected))
              break;
            if (spaceForStackInRange(preview, 9, 45) < preview.count)
              break;
            auto crafted = performOneCraft();
            if (!crafted)
              break;
            if (!expected)
              expected = *crafted;
            insertRangeReverse(*crafted, 9, 45);
            if (!crafted->empty())
              returnItemToInventory(std::move(*crafted));
          }
        } else if ((slotNum >= 1 && slotNum <= 8) || slotNum == 45) {
          insertRange(moving, 9, 45);
          setMenuSlot(slotNum, moving);
        } else {
          // Try equipping into an empty compatible armor slot first.
          for (int a = 5; a <= 8 && !moving.empty(); ++a) {
            if (getMenuSlot(a).empty() && canPlaceInMenuSlot(a, moving)) {
              ItemStack one = moving;
              one.count = 1;
              setMenuSlot(a, std::move(one));
              --moving.count;
              if (moving.count <= 0)
                moving = {};
            }
          }
          if (!moving.empty()) {
            if (slotNum < 36)
              insertRange(moving, 36, 45);
            else
              insertRange(moving, 9, 36);
          }
          setMenuSlot(slotNum, moving);
        }
      } else if (isCraftingMenu) {
        if (slotNum == 0) {
          std::optional<ItemStack> expected;
          while (canTakeFromMenuSlot(0)) {
            const ItemStack preview = getMenuSlot(0);
            if (expected && !preview.isSameItemSameComponents(*expected))
              break;
            if (spaceForStackInRange(preview, externalCount, totalSlots) <
                preview.count) {
              break;
            }
            auto crafted = performOneCraft();
            if (!crafted)
              break;
            if (!expected)
              expected = *crafted;
            insertRangeReverse(*crafted, externalCount, totalSlots);
            if (!crafted->empty())
              returnItemToInventory(std::move(*crafted));
          }
        } else if (slotNum < externalCount) {
          insertRange(moving, externalCount, totalSlots);
          setMenuSlot(slotNum, moving);
        } else {
          const int beforeCount = moving.count;
          insertRange(moving, 1, externalCount);
          if (moving.count == beforeCount) {
            if (slotNum < externalCount + 27)
              insertRange(moving, externalCount + 27, totalSlots);
            else
              insertRange(moving, externalCount, externalCount + 27);
          }
          setMenuSlot(slotNum, moving);
        }
      } else if (isMerchantMenu) {
        if (slotNum == 2) {
          bool tradedAny = false;
          while (canTakeFromMenuSlot(2)) {
            const ItemStack preview = openContainer_->merchantSlots[2];
            if (spaceForStackInRange(preview, externalCount, totalSlots) <
                preview.count) {
              break;
            }
            auto bought = performOneMerchantTrade();
            if (!bought)
              break;
            tradedAny = true;
            insertRange(*bought, externalCount, totalSlots);
            updateMerchantSellItem();
          }
          if (tradedAny) {
            if (AbstractVillager *merchant = findOpenMerchant())
              sendMerchantOffers(*merchant);
          }
        } else if (slotNum < externalCount) {
          insertRange(moving, externalCount, totalSlots);
          setMenuSlot(slotNum, moving);
        } else {
          insertRange(moving, 0, 2);
          if (!moving.empty()) {
            if (slotNum < externalCount + 27)
              insertRange(moving, externalCount + 27, totalSlots);
            else
              insertRange(moving, externalCount, externalCount + 27);
          }
          setMenuSlot(slotNum, moving);
        }
      } else if (isEnchantmentMenu) {
        if (slotNum == 0 || slotNum == 1) {
          insertRange(moving, externalCount, totalSlots);
        } else if (moving.id == "minecraft:lapis_lazuli") {
          insertRange(moving, 1, 2);
        } else if (getMenuSlot(0).empty()) {
          ItemStack single = moving;
          single.count = 1;
          setMenuSlot(0, std::move(single));
          --moving.count;
          if (moving.count <= 0)
            moving = {};
        }
        setMenuSlot(slotNum, moving);
      } else if (openContainer_->type == BlockEntityType::BrewingStand) {
        if (slotNum < externalCount) {
          insertRange(moving, externalCount, totalSlots);
        } else if (PotionBrewing::isBrewingFuel(moving)) {
          insertRange(moving, 4, 5);
          if (!moving.empty() && PotionBrewing::isIngredient(moving))
            insertRange(moving, 3, 4);
        } else if (PotionBrewing::isIngredient(moving)) {
          insertRange(moving, 3, 4);
        } else if (PotionBrewing::isContainer(moving) ||
                   moving.id == "minecraft:glass_bottle") {
          insertRange(moving, 0, 3);
        } else if (slotNum < externalCount + 27) {
          insertRange(moving, externalCount + 27, totalSlots);
        } else {
          insertRange(moving, externalCount, externalCount + 27);
        }
        setMenuSlot(slotNum, moving);
      } else if (isFurnaceType(openContainer_->type)) {
        if (slotNum == 2) {
          insertRangeReverse(moving, externalCount, totalSlots);
        } else if (slotNum == 0 || slotNum == 1) {
          insertRange(moving, externalCount, totalSlots);
        } else if (defaultRecipeRegistry().matchCooking(
                       furnaceRecipeKind(openContainer_->type), moving) !=
                   nullptr) {
          insertRange(moving, 0, 1);
        } else if (isFuelItem(moving)) {
          insertRange(moving, 1, 2);
        } else if (slotNum < externalCount + 27) {
          insertRange(moving, externalCount + 27, totalSlots);
        } else {
          insertRange(moving, externalCount, externalCount + 27);
        }
        setMenuSlot(slotNum, moving);
      } else {
        if (slotNum < externalCount)
          insertRange(moving, externalCount, totalSlots);
        else
          insertRange(moving, 0, externalCount);
        setMenuSlot(slotNum, moving);
      }
    }
  } else if (input == 2 && slotNum >= 0 && slotNum < totalSlots &&
             canTakeFromMenuSlot(slotNum)) { // SWAP
    const int invIdx =
        (buttonNum >= 0 && buttonNum <= 8)
            ? buttonNum
            : (buttonNum == 40 ? 40 : -1);
    if (invIdx >= 0) {
      if ((isPlayerInv || isCraftingMenu) && slotNum == 0) {
        if (inventory_[invIdx].empty()) {
          if (auto crafted = performOneCraft())
            inventory_[invIdx] = std::move(*crafted);
        }
      } else if (isMerchantMenu && slotNum == 2) {
        if (inventory_[invIdx].empty()) {
          if (auto bought = performOneMerchantTrade()) {
            inventory_[invIdx] = std::move(*bought);
            updateMerchantSellItem();
            if (AbstractVillager *merchant = findOpenMerchant())
              sendMerchantOffers(*merchant);
          }
        }
      } else {
        ItemStack a = getMenuSlot(slotNum);
        ItemStack b = inventory_[invIdx];
        if ((b.empty() ||
             (canPlaceInMenuSlot(slotNum, b) &&
              b.count <= slotMaxStack(slotNum, b))) &&
            (!isPlayerInv || slotNum != 0)) {
          // Avoid writing to the same backing slot if slotNum maps to invIdx.
          const int hotbarMenuSlot =
              isPlayerInv ? (invIdx == 40 ? 45 : 36 + invIdx)
                          : (invIdx <= 8 ? externalCount + 27 + invIdx : -1);
          if (hotbarMenuSlot != slotNum) {
            inventory_[invIdx] = a;
            setMenuSlot(slotNum, b);
          }
        }
      }
    }
  } else if (input == 3 && creativeMode && slotNum >= 0 &&
             slotNum < totalSlots && carriedItem_.empty()) { // CLONE
    ItemStack s = getMenuSlot(slotNum);
    if (!s.empty()) {
      ItemStack cloned = s;
      cloned.count = cloned.maxStackSize();
      carriedItem_ = std::move(cloned);
    }
  } else if (input == 4 && slotNum >= 0 && slotNum < totalSlots &&
             carriedItem_.empty() && canTakeFromMenuSlot(slotNum)) { // THROW
    if ((isPlayerInv || isCraftingMenu) && slotNum == 0) {
      if (world_->isChunkLoaded(chunkCoord(position_.x),
                                chunkCoord(position_.z))) {
        if (auto crafted = performOneCraft())
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(*crafted));
      }
    } else if (isMerchantMenu && slotNum == 2) {
      if (world_->isChunkLoaded(chunkCoord(position_.x),
                                chunkCoord(position_.z))) {
        if (auto bought = performOneMerchantTrade()) {
          world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(*bought));
          updateMerchantSellItem();
          if (AbstractVillager *merchant = findOpenMerchant())
            sendMerchantOffers(*merchant);
        }
      }
    } else {
      ItemStack s = getMenuSlot(slotNum);
      if (!s.empty() &&
          world_->isChunkLoaded(chunkCoord(position_.x),
                                chunkCoord(position_.z))) {
        const int dropCount = (buttonNum == 1) ? s.count : 1;
        ItemStack drop = s;
        drop.count = dropCount;
        world_->spawnItemAt(position_ + Vec3{0, 1.3, 0}, std::move(drop));
        s.count -= dropCount;
        setMenuSlot(slotNum, s.count > 0 ? s : ItemStack{});
      }
    }
  } else if (input == 5) { // QUICK_CRAFT
    const int header = buttonNum & 3;
    if (header == 0) {
      qcMode = 1;
      qcEvent = (buttonNum >> 2) & 3;
      qcSlots.clear();
    } else if (header == 1 && qcMode == 1 && slotNum >= 0 &&
               slotNum < totalSlots) {
      if (std::find(qcSlots.begin(), qcSlots.end(), slotNum) == qcSlots.end())
        qcSlots.push_back(slotNum);
    } else if (header == 2 && qcMode == 1) {
      const bool allowQuickCraft =
          (qcEvent != 2) || creativeMode;
      if (allowQuickCraft && !carriedItem_.empty() && !qcSlots.empty()) {
        std::vector<int> eligible;
        for (int s : qcSlots) {
          if (!canPlaceInMenuSlot(s, carriedItem_))
            continue;
          ItemStack cur = getMenuSlot(s);
          if (cur.empty() ||
              (canMerge(cur, carriedItem_) &&
               cur.count < slotMaxStack(s, cur))) {
            eligible.push_back(s);
          }
        }
        if (!eligible.empty()) {
          const int count = static_cast<int>(eligible.size());
          for (int s : eligible) {
            if (carriedItem_.empty())
              break;
            int add = 0;
            if (qcEvent == 0)
              add = std::max(1, carriedItem_.count / count);
            else if (qcEvent == 1)
              add = 1;
            else
              add = carriedItem_.maxStackSize();
            ItemStack cur = getMenuSlot(s);
            const int maxS = slotMaxStack(s, carriedItem_);
            const int cap = cur.empty() ? maxS : maxS - cur.count;
            const int place =
                qcEvent == 2 ? cap : std::min({add, cap, carriedItem_.count});
            if (place > 0) {
              ItemStack placed = carriedItem_;
              placed.count = (cur.empty() ? 0 : cur.count) + place;
              setMenuSlot(s, std::move(placed));
              if (qcEvent != 2)
                carriedItem_.count -= place;
            }
          }
          if (qcEvent == 2 || carriedItem_.count <= 0)
            carriedItem_ = {};
        }
      }
      qcMode = -1;
      qcSlots.clear();
    }
  } else if (input == 6 && !carriedItem_.empty()) { // PICKUP_ALL
    for (int pass = 0; pass < 2; ++pass) {
      for (int s = 0;
           s < totalSlots && carriedItem_.count < carriedItem_.maxStackSize();
           ++s) {
        if ((isPlayerInv && s == 0) || (isCraftingMenu && s == 0) ||
            (isMerchantMenu && s == 2) || !canTakeFromMenuSlot(s))
          continue;
        ItemStack cur = getMenuSlot(s);
        if (cur.empty() || !cur.isSameItemSameComponents(carriedItem_))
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

  if (!isPlayerInv && openContainer_ && isFurnaceType(openContainer_->type)) {
    const int furnaceSlot2After =
        getMenuSlot(2).empty() ? 0 : getMenuSlot(2).count;
    if (furnaceSlot2After < furnaceSlot2Before) {
      if (auto furnace = furnaceEntityAt(*world_, openContainer_->pos)) {
        awardFurnaceXpAndClear(
            *world_, *furnace,
            playerEntity_ ? playerEntity_->position : position_);
      }
    }
  }

  syncHeldEquipment();
  if (isPlayerInv) {
    sendPlayerInventoryContent();
  } else {
    if (isEnchantmentMenu) {
      if (containerMutated)
        updateEnchantmentMenuSlots();
    } else if (isMerchantMenu) {
      if (containerMutated)
        updateMerchantSellItem();
    } else if (isCraftingMenu) {
      if (containerMutated)
        updateCraftingOutput();
    } else if (containerMutated) {
      view.setChanged(*world_);
    }
    ++openContainer_->stateId;
    sendContainerContent();
    if (isFurnaceType(openContainer_->type))
      sendFurnaceMenuData(false);
  }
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
          ? withItemComponents(itemStack("minecraft:enchanted_book", target.count),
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
                    5.0f, true, &dmg);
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

AbstractVillager *Session::findOpenMerchant() const {
  if (!openContainer_ || !openContainer_->isMerchantMenu || !world_)
    return nullptr;
  for (const auto &e : world_->entities) {
    if (e && e->id == openContainer_->merchantEntityId && !e->isRemoved()) {
      return dynamic_cast<AbstractVillager *>(e.get());
    }
  }
  return nullptr;
}

void Session::openMerchantScreen(AbstractVillager &merchant) {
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

void Session::sendMerchantOffers(AbstractVillager &merchant) {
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

  auto writeItemCost = [&](Writer &out, const ItemStack &cost) {
    out.varInt(data_.registry.itemId(cost.id));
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
}

void Session::updateMerchantSellItem() {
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
  const auto &offers = merchant->getOffers(*world_).offers;
  std::optional<std::size_t> matchedIdx;
  const int hint = openContainer_->merchantSelectionHint;
  if (hint >= 0 && static_cast<std::size_t>(hint) < offers.size()) {
    const auto idx = static_cast<std::size_t>(hint);
    if (offers[idx].satisfiedBy(buyA, buyB) ||
        offers[idx].satisfiedBy(buyB, buyA)) {
      matchedIdx = idx;
    }
  }
  if (!matchedIdx) {
    for (std::size_t i = 0; i < offers.size(); ++i) {
      if (offers[i].satisfiedBy(buyA, buyB) ||
          offers[i].satisfiedBy(buyB, buyA)) {
        matchedIdx = i;
        break;
      }
    }
  }
  if (matchedIdx && !offers[*matchedIdx].isOutOfStock()) {
    openContainer_->merchantSlots[2] = offers[*matchedIdx].assemble();
    openContainer_->activeMerchantOfferIdx = matchedIdx;
  } else {
    openContainer_->merchantSlots[2] = {};
    openContainer_->activeMerchantOfferIdx.reset();
  }
}

void Session::selectTrade(int tradeIndex) {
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
    auto moveBackToInv = [&](int paySlot) -> bool {
      ItemStack s = openContainer_->merchantSlots[static_cast<std::size_t>(paySlot)];
      if (s.empty())
        return true;
      for (int i = 9; i <= 35 && !s.empty(); ++i) {
        if (!inventory_[i].empty() && inventory_[i].isSameItemSameComponents(s) &&
            inventory_[i].count < inventory_[i].maxStackSize()) {
          const int add =
              std::min(s.count, inventory_[i].maxStackSize() - inventory_[i].count);
          inventory_[i].count += add;
          s.count -= add;
        }
      }
      for (int i = 0; i <= 8 && !s.empty(); ++i) {
        if (!inventory_[i].empty() && inventory_[i].isSameItemSameComponents(s) &&
            inventory_[i].count < inventory_[i].maxStackSize()) {
          const int add =
              std::min(s.count, inventory_[i].maxStackSize() - inventory_[i].count);
          inventory_[i].count += add;
          s.count -= add;
        }
      }
      for (int i = 9; i <= 35 && !s.empty(); ++i) {
        if (inventory_[i].empty()) {
          const int take = std::min(s.count, s.maxStackSize());
          ItemStack placed = s;
          placed.count = take;
          inventory_[i] = std::move(placed);
          s.count -= take;
        }
      }
      for (int i = 0; i <= 8 && !s.empty(); ++i) {
        if (inventory_[i].empty()) {
          const int take = std::min(s.count, s.maxStackSize());
          ItemStack placed = s;
          placed.count = take;
          inventory_[i] = std::move(placed);
          s.count -= take;
        }
      }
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
            ItemStack &inv = inventory_[i];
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
  ++openContainer_->stateId;
  sendContainerContent();
}
} // namespace redstone::net
