#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/interaction.hpp"
#endif
#include "tuff/world/entity/entity_section_manager.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/world/entity/player_block_interaction.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/collision_context.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/building.hpp"
#endif

namespace tuff {
namespace {

bool canReplaceForPlacement(const BlockState &state, const ItemStack &held,
                            double hitY, Direction face,
                            bool replacingClickedOnBlock, bool sneaking) {
  BlockPlaceContext ctx;
  ctx.clickedFace = face;
  ctx.hitY = hitY;
  ctx.sneaking = sneaking;
  ctx.replacingClickedOnBlock = replacingClickedOnBlock;
  ctx.heldItem = held.empty() ? nullptr : &held;
  return state.block().canBeReplaced(state, ctx);
}

} // namespace

PlayerBlockInteraction::PlayerBlockInteraction(World &world, ServerPlayer &player)
    : mode(player.gameModeController(world)), requireLoadedAdjacent(true) {
  onItemUsed = [&player, &world](const ItemUseResult &result,
                                 const ItemStack &, int slot) {
    const auto &after = player.getInventoryItem(slot);
    if (result.useDurationTicks > 0 && !after.empty())
      player.startUsingItem(slot == 40 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand,
                            after, result.useDurationTicks);
    if (result.serverSwing && !player.isRemoved() && world.observers().entityAnimateObserver)
      world.observers().entityAnimateObserver(player.id, slot == 40 ? 3 : 0);
  };
}

bool PlayerBlockInteraction::trySleepInBed(Pos bedPos) {
  auto &world = mode.world();
  auto *player = mode.playerEntity();
  const auto notify = [&](std::string_view key) {
    if (bedMessage)
      bedMessage(key);
  };
  if (!player || !player->isAlive() ||
      player->isSpectator() || player->isSleeping()) {
    return false;
  }
  BlockState state = world.getBlock(bedPos);
  if (!state.block().isBed())
    return false;
  Direction facing = directionFromString(state.getView("facing", "north"));
  if (state.getView("part", "foot") != "head") {
    bedPos = bedPos.relative(facing);
    state = world.getBlock(bedPos);
    if (!state.block().isBed() || state.getView("part", "foot") != "head")
      return false;
    facing = directionFromString(state.getView("facing", "north"));
  }

  if (!world.dimension().bedWorks) {
    world.removeBlock(bedPos);
    if (mode.refresh) mode.refresh(bedPos);
    const Pos footPos = bedPos.relative(opposite(facing));
    if (world.getBlock(footPos).block().isBed()) {
      world.removeBlock(footPos);
      if (mode.refresh) mode.refresh(footPos);
    }
    DamageSource dmg = DamageSource::fromKind(DamageKind::Explosion);
    dmg.isExplosion = true;
    world.explode(nullptr,
                    {static_cast<double>(bedPos.x) + 0.5,
                     static_cast<double>(bedPos.y) + 0.5,
                     static_cast<double>(bedPos.z) + 0.5},
                    5.0f, true, &dmg, ExplosionInteraction::Block);
    return true;
  }

  if (propertyValue(state, PropertyKind::Occupied, 0) != 0) {
    bool kickedVillager = false;
    const auto &index = world.entitySectionManager();
    for (int id : index.villagerIds()) {
      auto e = index.findById(id);
      if (e && e->typeName() == "minecraft:villager") {
        if (auto *living = dynamic_cast<LivingEntity *>(e.get());
            living && living->isSleeping() && living->sleepingPos() == bedPos) {
          living->stopSleeping(world);
          kickedVillager = true;
          break;
        }
      }
    }
    if (!kickedVillager) {
      notify("block.minecraft.bed.occupied");
      return false;
    }
  }

  const auto dimension = dimensionId.empty() ? std::string_view(world.dimensionId()) : dimensionId;
  const bool spawnChanged =
      !player->respawnPos || *player->respawnPos != bedPos ||
      player->respawnDimensionId != dimension;
  // Matches 26.1 ServerPlayer.startSleepInBed (ServerPlayer.java:1190):
  // saves the player's current yaw and pitch with forced = false.
  player->respawnPos = bedPos;
  player->respawnDimensionId = dimension;
  player->respawnYaw = mode.yaw;
  player->respawnPitch = mode.pitch;
  player->respawnForced = false;
  if (spawnChanged)
    notify("block.minecraft.set_spawn");

  const auto rawTime = clocks ? clocks->state(BuiltinWorldClock::Overworld).totalTicks
                              : world.dayTime();
  const std::int64_t tod = ((rawTime % 24000) + 24000) % 24000;
  const bool canSleepTime =
      world.isThundering() ||
      (world.isRaining() ? (tod >= 12010 && tod <= 23991)
                           : (tod >= 12542 && tod <= 23459));
  if (!canSleepTime) {
    notify("block.minecraft.bed.no_sleep");
    return false;
  }

  if (!player->creative) {
    const Vec3 bedCenter{static_cast<double>(bedPos.x) + 0.5,
                         static_cast<double>(bedPos.y),
                         static_cast<double>(bedPos.z) + 0.5};
    const Aabb monsterBox{bedCenter.x - 8.0, bedCenter.y - 5.0,
                          bedCenter.z - 8.0, bedCenter.x + 8.0,
                          bedCenter.y + 5.0, bedCenter.z + 8.0};
    for (Entity *e : world.entitiesIn(monsterBox)) {
      if (e && e->isAlive() && dynamic_cast<const Monster *>(e)) {
        notify("block.minecraft.bed.not_safe");
        return false;
      }
    }
  }

  if (!player->sleepInBedAt(world, bedPos))
    return false;
  if (onSleep) onSleep();
  if (mode.refresh) mode.refresh(bedPos);
  return true;
}

PlayerBlockResult PlayerBlockInteraction::useOn(PlayerBlockHit hit, int handSlot) {
  World &world = mode.world();
  auto *actor = mode.playerEntity();
  const auto &canInteract = mode.canInteract;
  const auto &setSlot = mode.setSlot;
  const auto &items = mode.slot;
  const auto selected = mode.selected;
  const auto yaw = mode.yaw;
  const auto pitch = mode.pitch;
  const auto sneaking = mode.sneaking;
  const auto gameMaster = mode.gameMaster;
  const auto permissionLevel = mode.permission;
  const auto [clicked, face, hitX, hitY, hitZ, inside] = hit;
  if (!items || !setSlot || !canInteract || selected < 0 || selected > 8 ||
      (handSlot != selected && handSlot != 40))
    return {false, clicked, clicked, false};
  const int hand = handSlot == 40 ? 1 : 0;
  constexpr Direction directions[]{Direction::South, Direction::West,
                                   Direction::North, Direction::East};
  const auto facing =
      directions[static_cast<int>(std::floor(yaw / 90.0f + 0.5f)) & 3];
  const auto old = world.getBlock(clicked);
  ItemStack held = items(handSlot);
  const bool clickedReplaceable =
      canReplaceForPlacement(old, held, hitY, face, true, sneaking);
  const Pos target = clickedReplaceable ? clicked : clicked.relative(face);
  const bool creativeMode = !actor || actor->creative;
  if (!canInteract(clicked))
    return {false, target, target};
  if (mode.protectedBlock && mode.protectedBlock(clicked)) {
    if (mode.protectionMessage)
      mode.protectionMessage(clicked);
    return {false, target, target};
  }
  const bool spectatorMode =
      actor ? actor->spectator : (fallbackGameMode == 3);
  if (spectatorMode) {
    // Matches 26.1 ServerPlayerGameMode.useItemOn (ServerPlayerGameMode.java:350-358):
    // spectators skip all block/item mutation callbacks and may only open menu/container blocks.
    if (openMenu) {
      if (old.is(Blocks::LECTERN)) {
        if (propertyValue(old, PropertyKind::HasBook, 0) != 0)
          openMenu(clicked, old);
      } else if (old.is(Blocks::ENCHANTING_TABLE) ||
                 old.is(Blocks::CRAFTING_TABLE) || old.is(Blocks::ANVIL) ||
                 old.is(Blocks::CHIPPED_ANVIL) ||
                 old.is(Blocks::DAMAGED_ANVIL) || old.is(Blocks::GRINDSTONE) ||
                 old.is(Blocks::STONECUTTER) ||
                 old.is(Blocks::SMITHING_TABLE) || old.is(Blocks::LOOM) ||
                 old.is(Blocks::CARTOGRAPHY_TABLE) ||
                 old.is(Blocks::BEACON) ||
                 blockEntityTypeDesc(blockEntityTypeForBlock(old))
                     .isContainer()) {
        openMenu(clicked, old);
      }
    }
    return {true, target, target};
  }
#ifdef TUFF_CARPET
  if (carpet::flippinCactus && hand == 0 && held.id() == "minecraft:cactus" &&
      actor && actor->mayBuild) {
    const auto rotated = carpet::cactusRotation(old, face, hitX, hitY, hitZ);
    if (rotated != old && world.setBlock(clicked, rotated, 2 | 16))
      return {true, clicked, clicked, false};
  }
#endif
  bool itemUseFailed = false;
  const auto tryItemUseOn = [&](Pos usePos) -> bool {
    if (held.empty() || !canInteract(usePos))
      return false;
    if (actor && actor->isItemOnCooldown(held)) {
      itemUseFailed = true;
      return false;
    }
    // Local raycasts historically require a loaded, in-border adjacent cell.
    if (requireLoadedAdjacent && !canInteract(clicked.relative(face))) {
      itemUseFailed = true;
      return false;
    }
    ItemUseOnParams params;
    params.clickedPos = usePos;
    params.clickedFace = face;
    params.inside = inside;
    params.clickLocation = {usePos.x + hitX, usePos.y + hitY, usePos.z + hitZ};
    params.horizontalFacing = facing;
    params.playerYaw = yaw;
    params.playerPitch = pitch;
    params.creative = creativeMode;
    params.secondaryActive = sneaking;
    params.mainHand = (hand == 0);
    params.offhandBlocksAttacks =
        itemHasComponent(items(40), "minecraft:blocks_attacks");
    params.player = actor;
    params.callerTicksUse = true;
    ItemStack updatedHeld = held;
#ifdef TUFF_PLUGIN_LOADER
    // Item::useOn may change several cells or damage a tool before it
    // returns. TP_INTERACT / TP_BUCKET own the whole transaction.
    plugin::PhysicsCommit itemCommit(world);
    plugin::BucketUse bucket(mode, handSlot, held, &params);
#endif
    const ItemUseResult res = useItemOnBlock(world, updatedHeld, params);
    if (res.outcome == InteractionOutcome::Fail)
      itemUseFailed = true;
    if (!res.consumesAction()) {
#ifdef TUFF_PLUGIN_LOADER
      bucket.finish(false);
#endif
      return false;
    }
    if (updatedHeld != held) {
      setSlot(handSlot, std::move(updatedHeld));
    }
#ifdef TUFF_PLUGIN_LOADER
    bucket.finish(true);
#endif
    if (onItemUsed)
      onItemUsed(res, held, handSlot);
    return true;
  };
  bool blockConsumed = false;
  // ServerPlayerGameMode.useItemOn: sneaking only bypasses block interaction when
  // either hand holds an item.
  const bool suppressBlockUse =
      sneaking &&
      (!items(selected).empty() || !items(40).empty());
  const bool bypassBrushableBlockUse =
      !held.empty() && held.item() &&
      held.item()->behavior() == ItemBehaviorKind::Brush &&
      old.block().blockEntityType() == BlockEntityType::BrushableBlock;
  const bool useEggOnSpawner = held.item() &&
      held.item()->behavior() == ItemBehaviorKind::SpawnEgg &&
      (old.block().blockEntityType() == BlockEntityType::MobSpawner ||
       old.block().blockEntityType() == BlockEntityType::TrialSpawner);
  if (canInteract(clicked) && !suppressBlockUse && !bypassBrushableBlockUse &&
      !useEggOnSpawner) {
#ifdef TUFF_PLUGIN_LOADER
    plugin::Action blockUse(world, actor, TP_INTERACT);
    if (!plugin::allowUse(blockUse, mode, clicked, handSlot, held,
                          plugin::BlockUse | (static_cast<unsigned>(face) << 8))) {
      plugin::repairUseOn(mode, clicked, target, facing, old, held);
      return {false, target, target};
    }
    // TP_INTERACT owns block callbacks (door halves, cauldron + hand).
    plugin::PhysicsCommit blockCommit(world);
#endif
    bool consumeHeld = false;
    int consumeCount = 0;
    BlockUseContext useCtx;
    useCtx.playerHorizontalFacing = facing;
    useCtx.playerYaw = yaw;
    useCtx.playerPitch = pitch;
    useCtx.clickedFace = face;
    useCtx.hitX = hitX;
    useCtx.hitY = hitY;
    useCtx.hitZ = hitZ;
    useCtx.sneaking = sneaking;
    useCtx.creative = creativeMode;
    useCtx.permissionLevel = permissionLevel;
    useCtx.heldItem = held.empty() ? nullptr : &held;
    useCtx.consumeHeldItem = &consumeHeld;
    useCtx.consumeHeldCount = &consumeCount;
    useCtx.sourceEntity = actor;
    useCtx.userData = this;
    useCtx.openContainer = [](void *ud, Pos p, const BlockState &state) {
      auto &use = *static_cast<PlayerBlockInteraction *>(ud);
      if (!state.is(Blocks::ENDER_CHEST) && !state.is(Blocks::LECTERN)) {
        if (auto container = use.mode.world().containerEntity(p);
            container && !container->canUnlock(use.mode.slot(use.mode.selected))) {
          if (use.message)
            use.message("Container is locked!");
          return;
        }
      }
      if (use.openMenu)
        use.openMenu(p, state);
    };
    useCtx.sleepInBed = [](void *ud, Pos p) {
      static_cast<PlayerBlockInteraction *>(ud)->trySleepInBed(p);
    };
    useCtx.selectedHotbarSlot = selected;
    useCtx.getHotbarSlot = [&items](int slot) -> ItemStack {
      if ((slot < 0 || slot > 8) && slot != 40)
        return {};
      return items(slot);
    };
    useCtx.setHotbarSlot = [&setSlot](int slot, ItemStack stack) {
      if ((slot < 0 || slot > 8) && slot != 40)
        return;
      setSlot(slot, std::move(stack));
    };
    useCtx.giveItem = [&items, &setSlot](const ItemStack &stack) -> bool {
      if (stack.empty())
        return true;
      // A failed insertion may drop the entire stack. Commit only on success.
      std::vector<std::pair<int, ItemStack>> changes;
      ItemStack rem = stack;
      for (int i = 0; i <= 35 && !rem.empty(); ++i) {
        const auto &current = items(i);
        if (!current.empty() && current.isSameItemSameComponents(rem) &&
            current.count < current.maxStackSize()) {
          const int add = std::min(rem.count, current.maxStackSize() - current.count);
          ItemStack updated = current;
          updated.count += add;
          changes.emplace_back(i, std::move(updated));
          rem.count -= add;
        }
      }
      for (int i = 0; i <= 35 && !rem.empty(); ++i) {
        if (items(i).empty()) {
          const int take = std::min(rem.count, rem.maxStackSize());
          ItemStack placed = rem;
          placed.count = take;
          changes.emplace_back(i, std::move(placed));
          rem.count -= take;
        }
      }
      if (!rem.empty())
        return false;
      for (auto &[slot, item] : changes)
        setSlot(slot, std::move(item));
      return true;
    };

    const BlockEntityType oldBeType = old.block().blockEntityType();
    const bool filteredText =
        actor ? actor->isTextFilteringEnabled() : fallbackTextFiltering;
    const bool chainWallHangingSign =
        oldBeType == BlockEntityType::HangingSign &&
        wallHangingSignShouldChain(world, clicked, old, actor,
                                   held, face, filteredText);
    bool usedItemOn = false;
    if (chainWallHangingSign) {
      // WallHangingSignBlock.useItemOn returns InteractionResult.PASS directly
      // (bypassing both SignBlock.useItemOn and SignBlock.useWithoutItem) so
      // block placement chains another hanging sign.
    } else if (oldBeType == BlockEntityType::Shelf) {
      usedItemOn =
          shelfUseItemOnHand(world, clicked, old, useCtx, hand == 1);
    } else if (oldBeType == BlockEntityType::Beehive) {
      if (hand == 1 && actor && syncEquipment)
        syncEquipment();
      usedItemOn =
          beehiveUseItemOnHand(world, clicked, old, useCtx, hand == 1);
      if (usedItemOn && hand == 1 && actor) {
        const ItemStack afterOffhand = actor->getInventoryItem(40);
        if (afterOffhand != items(40))
          setSlot(40, afterOffhand);
      }
    } else if (old.block().isCauldron()) {
#ifdef TUFF_PLUGIN_LOADER
      std::optional<plugin::Action> cauldron;
      if (held.is(Items::BUCKET) || held.is(Items::WATER_BUCKET) ||
          held.is(Items::LAVA_BUCKET) || held.is(Items::POWDER_SNOW_BUCKET)) {
        cauldron.emplace(world, actor, TP_BUCKET);
        if (!plugin::allowUse(*cauldron, mode, clicked, handSlot, held,
                              plugin::Cauldron | (held.is(Items::BUCKET) ? plugin::BucketFill : 0u))) {
          blockUse.finish(false);
          return {false, target, target};
        }
      }
#endif
      usedItemOn =
          cauldronUseItemOnHand(world, clicked, old, useCtx, hand == 1);
#ifdef TUFF_PLUGIN_LOADER
      if (cauldron)
        cauldron->finish(usedItemOn);
#endif
    } else {
      usedItemOn = old.block().useItemOn(world, clicked, old, useCtx);
    }
    if (usedItemOn && (consumeHeld || consumeCount > 0) &&
        !creativeMode && !held.empty()) {
      const int deduct = consumeCount > 0 ? consumeCount : 1;
      ItemStack nextHeld = held;
      nextHeld.count = std::max(0, nextHeld.count - deduct);
      setSlot(handSlot,
              nextHeld.count > 0 ? std::move(nextHeld) : ItemStack{});
    }
    const bool mayBuildHere =
        actor ? actor->mayBuild
                      : (fallbackGameMode == 0 || fallbackGameMode == 1);
    // The legacy block callbacks only report consumption. Translate the
    // explicit PASS cases before applying the default block fallback.
    InteractionOutcome blockItemOutcome = InteractionOutcome::TryWithEmptyHand;
    if (usedItemOn) {
      blockItemOutcome = InteractionOutcome::Success;
    } else if (chainWallHangingSign ||
               (old.is(Blocks::NOTE_BLOCK) && face == Direction::Up &&
                held.item() &&
                itemHasTag(*held.item(), "minecraft:noteblock_top_instruments")
                    .value_or(false)) ||
               (old.block().isCandleCake() &&
                (held.is(Items::FLINT_AND_STEEL) ||
                 held.is(Items::FIRE_CHARGE))) ||
               (oldBeType == BlockEntityType::CopperGolemStatue &&
                held.item() &&
                itemHasTag(*held.item(), "minecraft:axes").value_or(false)) ||
               (old.is(Blocks::RESPAWN_ANCHOR) && hand == 0 &&
                items(40).is(Items::GLOWSTONE) &&
                propertyValue(old, PropertyKind::Charges, 0) < 4) ||
               (oldBeType == BlockEntityType::Lectern &&
                propertyValue(old, PropertyKind::HasBook, 0) == 0 &&
                (held.empty() ||
                 itemHasTag(held.id(), "minecraft:lectern_books")
                     .value_or(false))) ||
               (oldBeType == BlockEntityType::DecoratedPot &&
                !decoratedPotEntityAt(world, clicked))) {
      blockItemOutcome = InteractionOutcome::Pass;
    }
    bool callUseWithoutItem =
        hand == 0 && blockItemOutcome == InteractionOutcome::TryWithEmptyHand;
    if (callUseWithoutItem &&
        (oldBeType == BlockEntityType::CommandBlock ||
         oldBeType == BlockEntityType::StructureBlock ||
         oldBeType == BlockEntityType::Jigsaw ||
         oldBeType == BlockEntityType::TestBlock ||
         oldBeType == BlockEntityType::TestInstanceBlock) &&
        !gameMaster) {
      callUseWithoutItem = false;
    }
    if (callUseWithoutItem && !mayBuildHere &&
        (old.is(Blocks::REDSTONE_WIRE) || old.is(Blocks::REPEATER) ||
         old.is(Blocks::COMPARATOR))) {
      callUseWithoutItem = false;
    }
    std::shared_ptr<SignBlockEntity> signBeforeUse;
    if (callUseWithoutItem && SignBlockEntity::matchesType(oldBeType)) {
      signBeforeUse = world.getBlockEntity<SignBlockEntity>(clicked);
      if (signBeforeUse && !signBeforeUse->isWaxed && !mayBuildHere) {
        const Vec3 playerPos =
            actor ? actor->position : fallbackPosition;
        const bool isFront = signIsFacingFront(clicked, old, playerPos);
        if (!signHasClickCommands(*signBeforeUse, isFront, filteredText))
          callUseWithoutItem = false;
      }
    }
    const bool usedWithoutItem =
        callUseWithoutItem &&
        old.block().useWithoutItem(world, clicked, old, useCtx);
    blockConsumed = usedItemOn || usedWithoutItem;
    if (usedWithoutItem && signBeforeUse && !signBeforeUse->isWaxed && editExistingSign)
      editExistingSign(clicked, old);
#ifdef TUFF_PLUGIN_LOADER
    blockUse.finish(blockConsumed);
#endif
  }
  const Item *heldItemDef = held.empty() ? nullptr : held.item();
  const bool hasBlockToPlace =
      heldItemDef && !heldItemDef->primaryBlockName().empty();
  const bool mayBuild =
      actor ? actor->mayBuild : (fallbackGameMode == 0 || fallbackGameMode == 1);
  const bool canPlaceByMode =
      !spectatorMode &&
      (mayBuild || adventurePredicateAllows(world, clicked, held,
                                            "minecraft:can_place_on"));
  Pos notifyTarget = target;
  bool consumed = blockConsumed;
#ifdef TUFF_PLUGIN_LOADER
  std::optional<plugin::Action> itemUse;
  if (!blockConsumed && canPlaceByMode && !held.empty()) {
    itemUse.emplace(world, actor, TP_INTERACT);
    if (!plugin::allowUse(*itemUse, mode, clicked, handSlot, held,
                          plugin::ItemOn | (static_cast<unsigned>(face) << 8))) {
      plugin::repairUseOn(mode, clicked, target, facing, old, held);
      return {false, target, target};
    }
  }
#endif
  if (blockConsumed) {
    // Handled via Block::useItemOn / Block::useWithoutItem.
  } else if (!canPlaceByMode) {
    // Spectator or Adventure mode without matching can_place_on predicate.
  } else if (canInteract(clicked) && tryItemUseOn(clicked)) {
    consumed = true;
    // Handled via 26.1 Item::useOn (Axe, Shovel, Hoe, Honeycomb, FlintAndSteel,
    // FireCharge, BoneMeal, Minecart, ArmorStand, ItemFrame, EndCrystal,
    // SolidBucket).
  } else if (itemUseFailed || !hasBlockToPlace) {
    // Non-block items (or explicit Fail from Item::useOn) do not fall through
    // into block placement.
  } else if (heldItemDef->behavior() == ItemBehaviorKind::Bucket ||
             heldItemDef->behavior() == ItemBehaviorKind::MobBucket) {
    // BucketItem uses server-side raycast on use_item, not block placement.
  } else if (canInteract(clicked) && canInteract(target) && !held.empty() &&
             canReplaceForPlacement(world.getBlock(target), held, hitY, face,
                                    clickedReplaceable, sneaking)) {
    const std::string placeBlockId(heldItemDef->primaryBlockName());
    if (isSupportedBlock(placeBlockId) && placeBlockId != "minecraft:air" &&
        placeBlockId != "minecraft:water" && placeBlockId != "minecraft:lava") {
      BlockPlaceContext placeCtx;
      placeCtx.clickedPos = clicked;
      placeCtx.targetPos = target;
      placeCtx.clickedFace = face;
      placeCtx.horizontalFacing = facing;
      placeCtx.playerYaw = yaw;
      placeCtx.playerPitch = pitch;
      placeCtx.hitX = hitX;
      placeCtx.hitY = hitY;
      placeCtx.hitZ = hitZ;
      placeCtx.sneaking = sneaking;
      placeCtx.replacingClickedOnBlock = clickedReplaceable;
      placeCtx.heldItem = &held;
      placeCtx.sourceEntity = actor;
      const Block &placeBlock = blockByName(placeBlockId);
      bool placementContextValid = true;
      bool mustSurvive = true;
      if (placeBlock.is(Blocks::SCAFFOLDING)) {
        // Matches ScaffoldingBlockItem.updatePlacementContext / mustSurvive
        // (ScaffoldingBlockItem.java:21-70).
        mustSurvive = false;
        const Pos startPos = placeCtx.targetPos;
        const BlockState startState = world.getBlock(startPos);
        if (!startState.is(Blocks::SCAFFOLDING)) {
          if (!Blocks::SCAFFOLDING.canSurvive(
                  world, startPos, Blocks::SCAFFOLDING.defaultState())) {
            placementContextValid = false;
          }
        } else {
          const Direction scanDir =
              sneaking
                  ? (inside ? opposite(face) : face)
                  : (face == Direction::Up ? facing : Direction::Up);
          const int stepX = scanDir == Direction::East
                                ? 1
                                : (scanDir == Direction::West ? -1 : 0);
          const int stepY = scanDir == Direction::Up
                                ? 1
                                : (scanDir == Direction::Down ? -1 : 0);
          const int stepZ = scanDir == Direction::South
                                ? 1
                                : (scanDir == Direction::North ? -1 : 0);
          int horizontalDistance = 0;
          Pos scanPos = startPos.relative(scanDir);
          placementContextValid = false;
          while (horizontalDistance < 7) {
            if (scanPos.y < world.minY() || scanPos.y >= world.maxY() ||
                !world.isLoaded(scanPos) ||
                !world.worldBorder().isWithinBounds(scanPos)) {
              break;
            }
            const BlockState scanState = world.getBlock(scanPos);
            if (!scanState.is(Blocks::SCAFFOLDING)) {
              if (canReplaceForPlacement(scanState, held, hitY, face,
                                         clickedReplaceable, sneaking)) {
                placeCtx.clickedPos = scanPos;
                placeCtx.targetPos = scanPos;
                placeCtx.clickedFace = scanDir;
                placeCtx.hitX = 0.5 + stepX * 0.5;
                placeCtx.hitY = 0.5 + stepY * 0.5;
                placeCtx.hitZ = 0.5 + stepZ * 0.5;
                placeCtx.replacingClickedOnBlock = true;
                notifyTarget = scanPos;
                placementContextValid = true;
              }
              break;
            }
            scanPos = scanPos.relative(scanDir);
            if (scanDir != Direction::Up && scanDir != Direction::Down)
              ++horizontalDistance;
          }
        }
      }
      const Pos placeTarget = placeCtx.targetPos;
      auto placedState =
          placementContextValid
              ? placeBlock.getStateForPlacement(world, placeCtx)
              : std::nullopt;
      if (placedState && adjustPlacement &&
          placedState->block().canSurvive(world, placeTarget, *placedState))
        placedState = adjustPlacement(world, placeCtx, *placedState);
      bool valid = placedState.has_value() &&
                   (!mustSurvive ||
                    placedState->block().canSurvive(world, placeTarget,
                                                    *placedState));
      if (valid) {
        BlockState state = *placedState;
        bool ignoreSelf = actor && actor->isSpectator();
#ifdef TUFF_CARPET
        ignoreSelf |= actor && carpet::phases(*actor);
#endif
        const Aabb player =
            actor
                ? actor->boundingBox()
                : Aabb{fallbackPosition.x - .3, fallbackPosition.y, fallbackPosition.z - .3,
                       fallbackPosition.x + .3, fallbackPosition.y + 1.8, fallbackPosition.z + .3};
        const auto peers = extraPlayerBoxes ? extraPlayerBoxes() : std::vector<Aabb>{};
        const CollisionContext placeCollisionCtx =
            CollisionContext::placementContext(actor);
        for (const auto &box :
             collisionShape(world, placeTarget, state, placeCollisionCtx)) {
          const Aabb placed{placeTarget.x + box.x0 / 16,
                            placeTarget.y + box.y0 / 16,
                            placeTarget.z + box.z0 / 16,
                            placeTarget.x + box.x1 / 16,
                            placeTarget.y + box.y1 / 16,
                            placeTarget.z + box.z1 / 16};
          if (!ignoreSelf && voxelPartIntersects(placed, player))
            valid = false;
          // CollisionGetter.isUnobstructed / EntityGetter.isUnobstructed (EntityGetter.java:33-48)
          for (Entity *entity : world.entitiesIn(placed))
            if (entity && !(ignoreSelf && entity == actor) && !entity->isRemoved() &&
                (entity->blocksBuilding || entity->isPlayer()) &&
                !entity->isSpectator() &&
                voxelPartIntersects(placed, entity->boundingBox()))
              valid = false;
          for (const auto &peerBox : peers)
            if (voxelPartIntersects(placed, peerBox))
              valid = false;
        }
        if (valid && !isAirState(state)) {
          int placeFlags = state.block().isBed() ? 26 : 11;
#ifdef TUFF_CARPET
          if (!carpet::interactionUpdates)
            placeFlags = carpet::quietFlags(placeFlags);
#endif
#ifdef TUFF_PLUGIN_LOADER
          plugin::Placement placement(mode);
          if (!placement.allow(mode, placeTarget, state, handSlot, held,
                               static_cast<unsigned>(placeCtx.clickedFace) << 8)) {
            if (itemUse)
              itemUse->finish(false);
            return {false, target, notifyTarget};
          }
          // Both TP_PLACE decisions precede the first write. The companion
          // cell is installed later by setPlacedBy, after component updates.
          plugin::PhysicsCommit placementCommit(world);
#endif
          if (world.setBlock(placeTarget, state, placeFlags)) {
            consumed = true;
#ifdef TUFF_CARPET
            if (carpet::carpets && carpet::carpetAction && held.id().ends_with("_carpet") &&
                (held.id() != "minecraft:red_carpet" || permissionLevel >= 2)) {
              auto report = carpet::carpetAction(world, placeTarget, held.id());
              if (!report.empty() && message)
                message(report);
            }
#endif
            BlockState installed = world.getBlock(placeTarget);
            if (installed.sameBlock(state)) {
              // 1. BlockItem.updateBlockStateFromTag (BlockItem.java:70,118-130)
              BlockState modified = applyBlockStateComponent(installed, held);
              if (modified != installed) {
                world.setBlock(placeTarget, modified, 2);
                installed = modified;
              }
              // 2. BlockItem.updateCustomBlockEntityTag (BlockItem.java:71,146-168)
              const BlockEntityType beType =
                  blockEntityTypeForBlock(installed);
              const bool wasAutoCmd =
                  beType == BlockEntityType::CommandBlock &&
                  commandBlockEntityAt(world, placeTarget) &&
                  commandBlockEntityAt(world, placeTarget)->automatic;
              const bool loadedCustomBeData = applyTypedBlockEntityData(
                  world, placeTarget, installed, held,
                  gameMaster);
              if (loadedCustomBeData &&
                  beType == BlockEntityType::CommandBlock) {
                if (auto cmd = commandBlockEntityAt(world, placeTarget)) {
                  const bool nextAuto = cmd->automatic;
                  cmd->automatic = wasAutoCmd;
                  cmd->setAutomatic(world, placeTarget, nextAuto);
                }
              }
              // SignItem.updateCustomBlockEntityTag (SignItem.java:22-36):
              // open the sign editor iff updateCustomBlockEntityTag returns false.
              if (SignBlockEntity::matchesType(beType) && !loadedCustomBeData && editNewSign)
                editNewSign(placeTarget);
              if (loadedCustomBeData && installed.is(Blocks::LECTERN)) {
                if (auto lectern = lecternEntityAt(world, placeTarget);
                    lectern && lectern->hasBook()) {
                  lectern->resolveBookInWorld(world, placeTarget,
                                              actor);
                  if (propertyValue(installed, PropertyKind::HasBook, 0) == 0) {
                    installed =
                        installed.with(PropertyKind::HasBook, std::uint8_t{1});
                    world.setBlock(placeTarget, installed, 2);
                  }
                  storageSetChanged(world, placeTarget,
                                    BlockEntityType::Lectern);
                }
              }
              // 3. BlockItem.updateBlockEntityComponents (BlockItem.java:72,98-104)
              if (beType != BlockEntityType::Unknown && held.components &&
                  !held.components->empty()) {
                if (isContainerBlockEntityType(beType))
                  ensureContainerBlockEntity(world, placeTarget, installed);
                else
                  world.ensureBlockEntity(placeTarget, installed);
                if (auto be = world.getBlockEntity(placeTarget)) {
                  applyItemComponentsToBlockEntity(*be, held);
                  if (auto *cont =
                          blockEntityCast<ContainerBlockEntity>(be.get())) {
                    cont->setChanged(world);
                    world.notifyBlockEntityUpdate(placeTarget);
                  } else if (auto *beehive =
                                 blockEntityCast<BeehiveBlockEntity>(
                                     be.get())) {
                    // BeehiveBlockEntity.setChanged (BeehiveBlockEntity.java:95-114):
                    // evacuates bees immediately if FireBlock is in 3x3x3 neighborhood.
                    beehive->setChanged(world, placeTarget);
                  } else {
                    storageSetChanged(world, placeTarget, be->type);
                  }
                }
              }
              if (installed.is(Blocks::DECORATED_POT) && held.components) {
                if (const nbt::Tag *pd =
                        held.components->getExtra(ComponentId::PotDecorations);
                    pd && pd->isList()) {
                  world.ensureBlockEntity(placeTarget, installed);
                  if (auto pot = decoratedPotEntityAt(world, placeTarget)) {
                    const auto &list = pd->asList();
                    for (std::size_t idx = 0;
                         idx < DecoratedPotBlockEntity::kSides; ++idx) {
                      if (idx < list.size() && list[idx].isString() &&
                          !list[idx].asString().empty()) {
                        pot->sherds[idx] = list[idx].asString();
                      } else {
                        pot->sherds[idx] = "minecraft:brick";
                      }
                    }
                    pot->hasSherds = !pot->decorationsEmpty();
                    storageSetChanged(world, placeTarget,
                                      BlockEntityType::DecoratedPot);
                  }
                }
              }
              // 4. Block.setPlacedBy (BlockItem.java:73)
              // JukeboxBlock.setPlacedBy (JukeboxBlock.java:45-50)
              if (installed.is(Blocks::JUKEBOX)) {
                if (auto jb = jukeboxEntityAt(world, placeTarget);
                    jb && !jb->item.empty()) {
                  if (propertyValue(installed, PropertyKind::HasRecord, 0) == 0) {
                    installed = installed.with("has_record", "true");
                    world.setBlock(placeTarget, installed, 2);
                  }
                  jb->cachedState = installed;
                  storageSetChanged(world, placeTarget,
                                    BlockEntityType::Jukebox);
                }
              }
              // StructureBlock.setPlacedBy (StructureBlock.java:53-62)
              if (installed.is(Blocks::STRUCTURE_BLOCK) && actor) {
                world.ensureBlockEntity(placeTarget, installed);
                if (auto sb = structureBlockEntityAt(world, placeTarget)) {
                  sb->author = actor->username;
                  storageSetChanged(world, placeTarget,
                                    BlockEntityType::StructureBlock);
                }
              }
              installed.block().setPlacedBy(world, placeTarget, installed);
              if (onPlaced)
                onPlaced(installed);
            }
            world.gameEvent(
                GameEventId::BlockPlace, placeTarget,
                GameEventContext::of(actor, installed));
            if (!creativeMode) {
              ItemStack nextHeld = held;
              --nextHeld.count;
              setSlot(handSlot, nextHeld.count > 0 ? nextHeld : ItemStack{});
            }
          }
#ifdef TUFF_PLUGIN_LOADER
          placement.finish(consumed);
#endif
        }
      }
      // TODO: exact Mth trigonometric lookup ties, replaceable-by-item
      // predicates and arbitrary items. Never force-load a chunk on placement.
    } else if (diagnostic) {
      diagnostic("TODO: unsupported placement item");
    }
  }
#ifdef TUFF_PLUGIN_LOADER
  if (itemUse)
    itemUse->finish(consumed);
#endif
  return {consumed, target, notifyTarget};
}

} // namespace tuff
