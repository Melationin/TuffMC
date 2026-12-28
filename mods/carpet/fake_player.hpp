#pragma once

#include <tuff/world/block/entity/storage_entities.hpp>
#include <tuff/world/entity/player.hpp>
#include <tuff/world/entity/player_pickup.hpp>
#include <tuff/world/level/world_chunk_manager.hpp>
#include <tuff/world/entity/entity_event.hpp>
#include <tuff/world/entity/vehicles.hpp>
#include <tuff/world/entity/mob/equine.hpp>
#include <tuff/world/item/item_use.hpp>
#include <tuff/world/level/world_border.hpp>
#include <tuff/world/level/gameevent/game_event.hpp>
#include <tuff/world/level/collision_context.hpp>
#include <tuff/core/shapes.hpp>
#include <tuff/simulation/collision_kernel.hpp>
#include "world/entity/block_clip.hpp"

namespace tuff::carpet {

struct Action {
  int interval = 0;
  int remaining = 0;
  bool once = false;
  bool continuous = false;
  int cooldown = 0;

  bool due() {
    if (!interval || --remaining > 0)
      return false;
    remaining = interval;
    if (once)
      interval = 0;
    return true;
  }
};

class FakePlayer final : public ServerPlayer {
public:
  FakePlayer(World &level, Vec3 pos, std::string name, WorldChunkManager *manager)
      : ServerPlayer(level, pos, std::move(name)), manager_(manager) {
    permissionLevel = 0;
    onItemPickup = [this](const ItemStack &item) {
      return insertPlayerPickup(
          item, selectedSlot, creative,
          [&](int slot) -> const ItemStack & { return getInventoryItem(slot); },
          [&](int slot, ItemStack stack) { setInventoryItem(slot, std::move(stack)); });
    };
  }

  bool isClientAuthoritative() const override { return false; }
  void onAddedToWorld(World &level) override {
    ServerPlayer::onAddedToWorld(level);
    if (manager_) {
      chunk_ = currentChunk();
      manager_->addPlayer(ticket(), chunk_);
    }
  }

  void onRemovedFromWorld(World &level) override {
    if (manager_) {
      manager_->removePlayer(ticket());
      manager_ = nullptr;
    }
    ServerPlayer::onRemovedFromWorld(level);
  }

  bool face(float horizontal, float vertical) {
    if (!std::isfinite(horizontal) || !std::isfinite(vertical))
      return false;
    yaw = std::fmod(horizontal, 360.0f);
    pitch = std::clamp(vertical, -90.0f, 90.0f);
    setYHeadRot(yaw);
    yBodyRot = yaw;
    return true;
  }

  void stopMovement() {
    forward = strafe = xxa = zza = 0;
    setShiftKeyDown(false);
    setSprinting(false);
  }

  bool mountNearby(bool anything) {
    auto *world = lastWorldPtr();
    if (!world || isSpectator() || !world->isChunkLoaded(currentChunk().x, currentChunk().z))
      return false;
    Entity *closest = nullptr;
    double best = std::numeric_limits<double>::infinity();
    for (auto *e : world->entitiesIn(boundingBox().inflate(3, 1, 3))) {
      if (!e || e->isPlayer() || !e->isAlive() || e->isSpectator() ||
          e == getVehicle().get() || !world->worldBorder().isWithinBounds(e->position))
        continue;
      auto *cart = dynamic_cast<Minecart *>(e);
      if (!anything && !(cart && cart->isRideable()) && !dynamic_cast<Boat *>(e) &&
          !dynamic_cast<AbstractHorse *>(e))
        continue;
      const double d = (e->position - position).lengthSqr();
      if (d < best) {
        closest = e;
        best = d;
      }
    }
    if (!closest)
      return false;
    if (!anything && dynamic_cast<AbstractHorse *>(closest))
      return closest->interact(*world, *this);
    return startRiding(*closest, true, true);
  }

  void selectHotbar(int slot) {
    if (slot != selectedSlot && isUsingItem() && !isUsingOffHand())
      stopUsingItem();
    setSelectedSlot(slot);
  }

  bool dropSlot(int slot, bool wholeStack) {
    auto *world = lastWorldPtr();
    const auto chunk = currentChunk();
    if (!world || !world->isChunkLoaded(chunk.x, chunk.z) || isSpectator() ||
        !isAlive() || slot < -2 || slot > 40)
      return false;
    if (slot == -2) {
      for (int i = 40; i >= 0; --i)
        if (!dropSlot(i, wholeStack))
          return false;
      return true;
    }
    if (slot == -1)
      slot = selectedSlot;
    ItemStack held = getInventoryItem(slot);
    if (held.empty())
      return true;
    if (isUsingItem() && slot == (isUsingOffHand() ? 40 : selectedSlot))
      stopUsingItem();
    ItemStack thrown = held;
    if (!wholeStack)
      thrown.count = 1;
    held.count -= thrown.count;
    setInventoryItem(slot, held.count > 0 ? held : ItemStack{});
    if (!drop(*world, thrown, false, true)) {
      held.count += thrown.count;
      setInventoryItem(slot, std::move(held));
      return false;
    }
    return true;
  }

  void releaseHeld() {
    if (!isUsingItem())
      return;
    const int slot = isUsingOffHand() ? 40 : selectedSlot;
    auto held = getInventoryItem(slot);
    auto *world = lastWorldPtr();
    if (world && world->isChunkLoaded(currentChunk().x, currentChunk().z) &&
        isAlive() && !isSpectator() && !held.empty() &&
        held.isSameItemSameComponents(useItem()) && held.item() &&
        held.item()->behaviours().releaseUsing) {
      auto params = airParams(*world, slot);
      releaseUsingItem(*world, held, params, ticksUsingItem());
      if (held != getInventoryItem(slot))
        setInventoryItem(slot, std::move(held));
    }
    stopUsingItem();
  }

  void stop() {
    releaseHeld();
    dropAction = dropStackAction = swapAction = {};
    jumpAction = useAction = attackAction = {};
    stopMovement();
  }

  void tick(World &level) override {
    if (!isAlive()) {
      discard();
      return;
    }
    updateTicket();
    // Wait for a ticketed spawn to be loaded before applying gravity.
    // A player above build height or falling into the void still ticks.
    if (manager_ && !level.isChunkLoaded(chunk_.x, chunk_.z))
      return;
    if (level.runsNormally()) {
      if (isUsingItem() && !useAction.continuous)
        releaseHeld();
      // EntityPlayerActionPack.onUpdate: a consumed use takes priority
      // over attack. Only holding use retains the three intervening ticks.
      bool used = false;
      if (useAction.due() && !isSpectator()) {
        if (useAction.cooldown > 0) {
          --useAction.cooldown;
          used = true;
        } else if (isUsingItem()) {
          used = true;
        } else if (useHeld(level)) {
          used = true;
          if (useAction.continuous)
            useAction.cooldown = 3;
        }
      }
      if (!used && attackAction.due() && isAlive() && !isSpectator())
        attackEntity(level);
      if (isAlive() && !isSpectator()) {
        if (jumpAction.due() && onGround)
          jumpFromGround(level);
        if (dropAction.due())
          dropSlot(-1, false);
        if (dropStackAction.due())
          dropSlot(-1, true);
        if (swapAction.due()) {
          stopUsingItem();
          auto main = getInventoryItem(selectedSlot);
          auto off = getInventoryItem(40);
          if (main != off) {
            setInventoryItem(40, std::move(main));
            setInventoryItem(selectedSlot, std::move(off));
            level.broadcastEntityEventToTrackingOnly(*this, EntityEvent::SwapHands);
          }
        }
      }
    }
    const float scale = isShiftKeyDown() ? 0.3f : 1.0f;
    xxa = strafe * scale;
    zza = forward * scale;
    if (!isRemoved())
      ServerPlayer::tick(level);
    if (!isAlive())
      discard();
    else
      updateTicket();
  }

  float forward = 0, strafe = 0;
  Action jumpAction, useAction, attackAction, dropAction, dropStackAction, swapAction;

private:
  // Real sessions use a positive 32-bit player ID. Keep tickets disjoint.
  PlayerTicketId ticket() const { return (PlayerTicketId{1} << 63) | unsigned(id); }
  ChunkTicketPos currentChunk() const {
    return {int(std::floor(position.x / 16)), int(std::floor(position.z / 16))};
  }

  void updateTicket() {
    if (manager_ && chunk_ != currentChunk()) {
      chunk_ = currentChunk();
      manager_->movePlayer(ticket(), chunk_);
    }
  }

  auto pickEntity(World &level, Vec3 origin, Vec3 reach) {
    return level.clipEntity(this, origin, origin + reach,
                            boundingBox().expandTowards(reach).inflate(1),
                            [](const Entity &e) {
                              return e.isPickable() && !e.isSpectator() && e.isAlive();
                            });
  }

  void attackEntity(World &level) {
    const Vec3 origin = eyePosition();
    const Vec3 reach = getLookAngle() * entityInteractionRange();
    auto hit = pickEntity(level, origin, reach);
    if (!hit || !level.worldBorder().isWithinBounds(hit->entity->position) ||
        clipBlockOutline(level, origin, hit->location).hit ||
        !isWithinEntityInteractionRange(*hit->entity, 0))
      return;
    // Carpet 26.1 ATTACK distinguishes holding attack from repeated clicks.
    if (!attackAction.continuous)
      attack(level, *hit->entity);
    resetAttackStrengthTicker();
  }

  ItemUseParams airParams(World &level, int slot) {
    ItemUseParams params;
    params.player = this;
    params.eyePos = eyePosition();
    params.yaw = yaw;
    params.pitch = pitch;
    params.creative = creative;
    params.sneaking = isShiftKeyDown();
    params.mainHand = slot != 40;
    params.reach = blockInteractionRange();
    params.callerTicksUse = true;
    params.canVisitBlock = [&level](Pos pos) { return level.isLoaded(pos); };
    params.canInteract = [&level](Pos pos) {
      return level.isLoaded(pos) && level.worldBorder().isWithinBounds(pos);
    };
    params.creativeGiveItem = [this](const ItemStack &stack) {
      for (int i = 0; i <= 40; ++i)
        if (getInventoryItem(i).isSameItemSameComponents(stack))
          return;
      onItemPickup(stack);
    };
    params.findOrConsumeProjectile = [this](bool consume) -> std::optional<ItemStack> {
      for (int i = -2; i < 36; ++i) {
        const int index = i == -2 ? 40 : i == -1 ? selectedSlot : i;
        auto ammo = getInventoryItem(index);
        if (ammo.empty() || (ammo.id() != "minecraft:arrow" &&
            ammo.id() != "minecraft:tipped_arrow" && ammo.id() != "minecraft:spectral_arrow"))
          continue;
        if (consume)
          setInventoryItem(index, --ammo.count > 0 ? ammo : ItemStack{});
        ammo.count = 1;
        return ammo;
      }
      return std::nullopt;
    };
    return params;
  }

  bool applyUse(int slot, const ItemStack &before, ItemStack &after,
                const ItemUseResult &result) {
    if (after != before)
      setInventoryItem(slot, after.empty() ? ItemStack{} : after);
    if (!result.consumesAction())
      return false;
    int duration = result.useDurationTicks;
    if (result.outcome == InteractionOutcome::Consume && before.item() &&
        (before.item()->behavior() == ItemBehaviorKind::Bow ||
         before.item()->behavior() == ItemBehaviorKind::Trident))
      duration = 72000;
    if (duration > 0 && !after.empty())
      startUsingItem(slot == 40 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand,
                     after, duration);
    return true;
  }

  // TODO: specialized placement (scaffolding, block entity data and multi-block
  // items) needs the additional handling currently owned by Session.
  bool placeSimple(World &level, int slot, const ItemStack &held,
                   const BlockHitResult &hit, const BlockUseContext &use) {
    const auto name = held.item()->primaryBlockName();
    if (held.item()->behavior() != ItemBehaviorKind::Block || name.empty() || name != held.id() ||
        !isSupportedBlock(std::string(name)))
      return false;
    const auto &block = blockByName(std::string(name));
    if (block.blockEntityType() != BlockEntityType::Unknown || block.isBed())
      return false;
    BlockPlaceContext ctx;
    ctx.clickedPos = ctx.targetPos = hit.pos;
    ctx.clickedFace = hit.direction;
    ctx.horizontalFacing = use.playerHorizontalFacing;
    ctx.playerYaw = yaw;
    ctx.playerPitch = pitch;
    ctx.hitX = use.hitX;
    ctx.hitY = use.hitY;
    ctx.hitZ = use.hitZ;
    ctx.sneaking = isShiftKeyDown();
    ctx.heldItem = &held;
    ctx.sourceEntity = this;
    ctx.replacingClickedOnBlock = true;
    const auto clicked = level.getBlock(hit.pos);
    if (!clicked.block().canBeReplaced(clicked, ctx)) {
      ctx.replacingClickedOnBlock = false;
      ctx.targetPos = hit.pos.relative(hit.direction);
    }
    const auto pos = ctx.targetPos;
    if (!level.isLoaded(pos) || !level.worldBorder().isWithinBounds(pos))
      return false;
    const auto old = level.getBlock(pos);
    if (!old.block().canBeReplaced(old, ctx))
      return false;
    const auto state = block.getStateForPlacement(level, ctx);
    if (!state || state->isAir() || !state->block().canSurvive(level, pos, *state))
      return false;
    const auto collision = CollisionContext::placementContext(this);
    for (const auto &box : collisionShape(level, pos, *state, collision)) {
      const Aabb placed{pos.x + box.x0 / 16, pos.y + box.y0 / 16, pos.z + box.z0 / 16,
                        pos.x + box.x1 / 16, pos.y + box.y1 / 16, pos.z + box.z1 / 16};
      for (auto *e : level.entitiesIn(placed))
        if (e && !e->isRemoved() && !e->isSpectator() && (e->blocksBuilding || e->isPlayer()) &&
            voxelPartIntersects(placed, e->boundingBox()))
          return false;
    }
    if (!level.setBlock(pos, *state, 11))
      return false;
    auto installed = level.getBlock(pos);
    if (installed.sameBlock(*state)) {
      const auto modified = applyItemBlockStateComponent(held, installed);
      if (modified != installed) {
        level.setBlock(pos, modified, 2);
        installed = modified;
      }
      installed.block().setPlacedBy(level, pos, installed);
    }
    level.gameEvent(GameEventId::BlockPlace, pos, GameEventContext::of(this, installed));
    if (!creative) {
      auto next = held;
      setInventoryItem(slot, --next.count > 0 ? next : ItemStack{});
    }
    return true;
  }

  bool useBlock(World &level, const BlockHitResult &hit, int slot, const ItemStack &held) {
    const auto state = level.getBlock(hit.pos);
    const auto type = state.block().blockEntityType();
    if (!canUseGameMasterBlocks() &&
        (type == BlockEntityType::CommandBlock || type == BlockEntityType::StructureBlock ||
         type == BlockEntityType::Jigsaw || type == BlockEntityType::TestBlock ||
         type == BlockEntityType::TestInstanceBlock))
      return false;
    BlockUseContext use;
    use.sourceEntity = this;
    use.creative = creative;
    use.sneaking = isShiftKeyDown();
    use.playerYaw = yaw;
    use.playerPitch = pitch;
    constexpr Direction facing[] = {Direction::South, Direction::West,
                                    Direction::North, Direction::East};
    use.playerHorizontalFacing = facing[int(std::floor(yaw / 90 + 0.5)) & 3];
    use.clickedFace = hit.direction;
    use.hitX = hit.location.x - hit.pos.x;
    use.hitY = hit.location.y - hit.pos.y;
    use.hitZ = hit.location.z - hit.pos.z;
    use.selectedHotbarSlot = selectedSlot;
    bool consume = false;
    int count = 0;
    use.consumeHeldItem = &consume;
    use.consumeHeldCount = &count;
    use.heldItem = held.empty() ? nullptr : &held;
    use.getHotbarSlot = [this](int i) { return getInventoryItem(i); };
    use.setHotbarSlot = [this](int i, ItemStack item) { setInventoryItem(i, std::move(item)); };
    // Block callbacks may drop the entire stack on failure. Avoid committing
    // partial insertion in that case (unlike normal item entity pickup).
    use.giveItem = [this](const ItemStack &item) {
      auto staged = inventory;
      const int accepted = insertPlayerPickup(
          item, selectedSlot, false,
          [&](int i) -> const ItemStack & { return staged[i]; },
          [&](int i, ItemStack next) { staged[i] = std::move(next); });
      if (accepted != item.count)
        return false;
      for (int i = 0; i <= 40; ++i)
        if (inventory[i] != staged[i])
          setInventoryItem(i, std::move(staged[i]));
      return true;
    };
    if (!use.sneaking || (getInventoryItem(selectedSlot).empty() && getInventoryItem(40).empty())) {
      bool used;
      if (type == BlockEntityType::Shelf)
        used = shelfUseItemOnHand(level, hit.pos, state, use, slot == 40);
      else if (type == BlockEntityType::Beehive)
        used = beehiveUseItemOnHand(level, hit.pos, state, use, slot == 40);
      else if (state.block().isCauldron())
        used = cauldronUseItemOnHand(level, hit.pos, state, use, slot == 40);
      else
        used = state.block().useItemOn(level, hit.pos, state, use);
      if (used) {
        if (!creative && !held.empty() && (consume || count > 0)) {
          auto next = held;
          next.count -= std::max(1, count);
          setInventoryItem(slot, next.count > 0 ? next : ItemStack{});
        }
        return true;
      }
      if (slot != 40 && state.block().useWithoutItem(level, hit.pos, state, use))
        return true;
    }
    if (held.empty() || !held.item() || !mayBuild || isItemOnCooldown(held))
      return false;
    const auto adjacent = hit.pos.relative(hit.direction);
    if (!level.worldBorder().isWithinBounds(adjacent) || !level.isLoaded(adjacent))
      return false;
    ItemUseOnParams on;
    on.clickedPos = hit.pos;
    on.clickedFace = hit.direction;
    on.clickLocation = hit.location;
    on.inside = hit.inside;
    on.horizontalFacing = use.playerHorizontalFacing;
    on.playerYaw = yaw;
    on.playerPitch = pitch;
    on.creative = creative;
    on.secondaryActive = use.sneaking;
    on.mainHand = slot != 40;
    on.offhandBlocksAttacks = itemHasComponent(getInventoryItem(40), "minecraft:blocks_attacks");
    on.player = this;
    on.callerTicksUse = true;
    auto updated = held;
    const auto result = useItemOnBlock(level, updated, on);
    if (applyUse(slot, held, updated, result))
      return true;
    return result.outcome == InteractionOutcome::Pass && placeSimple(level, slot, held, hit, use);
  }

  bool useHeld(World &level) {
    const Vec3 from = eyePosition();
    const auto reach = getLookAngle() * blockInteractionRange();
    const auto hit = clipBlockOutline(level, from, from + reach);
    auto entity = pickEntity(level, from, hit.hit ? hit.location - from : reach);
    if (entity && (!isWithinEntityInteractionRange(*entity->entity, 0) ||
                   !level.worldBorder().isWithinBounds(entity->entity->position)))
      return false;
    if (!entity && hit.hit && (!level.isLoaded(hit.pos) ||
                               !level.worldBorder().isWithinBounds(hit.pos)))
      return false;
    for (int slot : {selectedSlot, 40}) {
      const auto held = getInventoryItem(slot);
      if (entity) {
        auto &target = *entity->entity;
        if (slot != 40 && !target.isPlayer() && target.interact(level, *this))
          return true;
        if (!held.empty() && !isItemOnCooldown(held) && !target.isPlayer()) {
          if (auto *living = dynamic_cast<LivingEntity *>(&target)) {
            auto updated = held;
            const auto result = interactItemOnLivingEntity(level, updated, *this, *living,
                                                           creative, slot != 40);
            if (applyUse(slot, held, updated, result))
              return true;
          }
        }
      } else if (hit.hit && useBlock(level, hit, slot, held)) {
        return true;
      }
      if (held.empty() || !held.item() || isItemOnCooldown(held))
        continue;
      auto updated = held;
      auto params = airParams(level, slot);
      const auto result = useItemInAir(level, updated, params);
      if (applyUse(slot, held, updated, result))
        return true;
    }
    return false;
  }

  WorldChunkManager *manager_;
  ChunkTicketPos chunk_{};
};

} // namespace tuff::carpet
