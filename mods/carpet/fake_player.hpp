#pragma once

#include "player_persistence.hpp"
#include <tuff/world/entity/local_player_menu.hpp>

#include <tuff/world/block/entity/storage_entities.hpp>
#include <tuff/world/entity/player_game_mode.hpp>
#include <tuff/world/entity/player_menu.hpp>
#include <tuff/world/block/entity/containers.hpp>
#include <tuff/world/entity/player.hpp>
#include "tuff/world/entity/player_block_interaction.hpp"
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

  std::function<bool(const World &, Pos)> spawnProtected;
  const WorldClocks *clocks = nullptr;

  bool isClientAuthoritative() const override { return false; }
  void onAddedToWorld(World &level) override {
    ServerPlayer::onAddedToWorld(level);
    if (manager_) {
      chunk_ = currentChunk();
      manager_->addPlayer(ticket(), chunk_);
    }
  }

  void onRemovedFromWorld(World &level) override {
    abortMining(level);
    closeMenu(level);
    saveRemovedFakePlayer(*this, level);
    screens_.reset();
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
    return actions(*world).dropSlot(slot, wholeStack);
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
      actions(*world).releaseItem(slot, ticksUsingItem());
    }
    stopUsingItem();
  }

  std::unique_ptr<LocalPlayerMenu> (*createMenu)(World &, ServerPlayer &) = nullptr;

  LocalPlayerMenu *screens() {
    if (!screens_ && createMenu && lastWorldPtr())
      screens_ = createMenu(*lastWorldPtr(), *this);
    return screens_.get();
  }
  void closeCurrentMenu() {
    if (auto *level = lastWorldPtr())
      closeMenu(*level);
  }
  std::vector<ItemStack> pendingMenuItems() const {
    auto items = screens_ ? screens_->pending() : std::vector<ItemStack>{};
    items.insert(items.end(), recovery_.begin(), recovery_.end());
    return items;
  }
  void restoreMenuItems(std::vector<ItemStack> items) {
    recovery_ = std::move(items);
    returnPendingItems();
  }

  bool quickMove(int index) {
    auto *level = lastWorldPtr();
    if (!level || !isAlive() || isSpectator())
      return false;
    if (auto *menu = screens())
      return menu->click(index, 0, 1);
    if (menu_.valid(*level, *this)) {
      auto view = resolveContainerView(*level, menu_.pos, false);
      return quickMoveStorage(*level, *this, view, index);
    }
    if (vehicleMenu_ && vehicleInRange(*level))
      for (const auto &e : level->entities)
        if (e && e->id == *vehicleMenu_)
          if (auto *storage = dynamic_cast<ContainerEntity *>(e.get()))
            return quickMoveStorage(*level, *this, *storage, index);
    return false;
  }

  void stop() {
    if (auto *level = lastWorldPtr()) {
      abortMining(*level);
      closeMenu(*level);
    }
    hitDelay_ = 0;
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
    if (!recovery_.empty())
      returnPendingItems();
    if (screens_)
      screens_->tick();
    if (menu_.size && !menu_.valid(level, *this))
      closeMenu(level);
    if (vehicleMenu_ && !vehicleInRange(level))
      closeMenu(level);
    if (level.runsNormally()) {
      if (breaking_.active())
        actions(level).tickBlockBreaking(breaking_);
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
        attackTarget(level);
      else if (breaking_.current)
        abortMining(level);
      if (isAlive() && !isSpectator()) {
        if (jumpAction.due() && onGround)
          jumpFromGround(level);
        if (dropAction.due())
          dropSlot(-1, false);
        if (dropStackAction.due())
          dropSlot(-1, true);
        if (swapAction.due()) {
          stopUsingItem();
          actions(level).swapHands();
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

  BlockBreakingState breaking_;
  float damage_ = 0;
  int hitDelay_ = 0;
  std::unique_ptr<LocalPlayerMenu> screens_;
  std::vector<ItemStack> recovery_;

  void returnPendingItems() {
    auto *level = lastWorldPtr();
    for (auto &item : recovery_) {
      // Never let creative inventory semantics swallow overflow on restore.
      const int n = insertPlayerPickup(item, selectedSlot, false,
          [&](int i) -> const ItemStack & { return getInventoryItem(i); },
          [&](int i, ItemStack stack) { setInventoryItem(i, std::move(stack)); });
      item.count -= n;
      if (!item.empty() && level && level->isChunkLoaded(currentChunk().x, currentChunk().z)
          && drop(*level, item, false, false))
        item = {};
    }
    std::erase_if(recovery_, [](const ItemStack &item) { return item.empty(); });
  }

  // Core-only embedders without a menu host retain basic storage operations.
  PlayerContainer menu_;
  std::optional<int> vehicleMenu_;

  bool vehicleInRange(World &level) const {
    for (const auto &target : level.entities)
      if (target && target->id == *vehicleMenu_)
        return target->isAlive() && (target->position - position).lengthSqr() <= 64.0;
    return false;
  }

  void closeMenu(World &level) {
    if (screens_)
      screens_->close();
    if (menu_.size)
      menu_.close(level, this);
    if (vehicleMenu_) {
      for (const auto &e : level.entities)
        if (e && e->id == *vehicleMenu_) {
          actions(level).vehicleMenuEvent(*e, false);
          break;
        }
      vehicleMenu_.reset();
    }
  }

  ServerPlayerGameMode actions(World &level) {
    ServerPlayerGameMode mode(level, this, selectedSlot);
    if (spawnProtected)
      mode.protectedBlock = [this, &level](Pos p) { return spawnProtected(level, p); };
    return mode;
  }

  bool openMenu(World &level, Pos p) {
    if (auto *menu = screens()) {
      menu->openBlock(p);
      return true;
    }
    ServerPlayerGameMode mode(level, this, selectedSlot);
    return mode.openContainer(p, menu_, [&] { closeMenu(level); }).valid();
  }

  void abortMining(World &level) {
    if (breaking_.active())
      actions(level).clear(breaking_);
    damage_ = 0;
  }

  void attackTarget(World &level) {
    const auto from = eyePosition();
    const auto look = getLookAngle();
    const auto hit = clipBlockOutline(level, from, from + look * blockInteractionRange());
    auto entity = pickEntity(level, from, look * entityInteractionRange());
    if (entity && (!hit.hit || (entity->location - from).lengthSqr() <
                               (hit.location - from).lengthSqr())) {
      abortMining(level);
      auto &target = *entity->entity;
      if (!level.worldBorder().isWithinBounds(target.position) ||
          !isWithinEntityInteractionRange(target, 0))
        return;
      if (!attackAction.continuous)
        attack(level, target);
      resetAttackStrengthTicker();
      return;
    }
    if (!hit.hit || !level.isLoaded(hit.pos) || !level.worldBorder().isWithinBounds(hit.pos)) {
      abortMining(level);
      return;
    }
    if (hitDelay_ > 0) {
      --hitDelay_;
      return;
    }
    auto mode = actions(level);
    if (breaking_.current != hit.pos || creative) {
      abortMining(level);
      mode.handleBlockBreak(breaking_, DigAction::Start, hit.pos, hit.direction);
      if (creative)
        hitDelay_ = 5;
      return;
    }
    // Carpet holds the mouse locally and sends STOP when the client-side
    // damage reaches 1. The shared server check still handles early stops.
    damage_ += mode.blockDestroyProgress(level.getBlock(hit.pos), getInventoryItem(selectedSlot));
    if (damage_ >= 1.0f) {
      mode.handleBlockBreak(breaking_, DigAction::Stop, hit.pos, hit.direction);
      damage_ = 0;
      hitDelay_ = 5;
    }
  }

  bool useBlock(World &level, const BlockHitResult &hit, int slot, const ItemStack &) {
    PlayerBlockInteraction use(level, *this);
    use.clocks = clocks;
    if (spawnProtected)
      use.mode.protectedBlock = [this, &level](Pos p) { return spawnProtected(level, p); };
    use.openMenu = [this, &level](Pos p, const BlockState &) { (void)openMenu(level, p); };
    const PlayerBlockHit target{hit.pos, hit.direction, hit.location.x - hit.pos.x,
                                hit.location.y - hit.pos.y, hit.location.z - hit.pos.z,
                                hit.inside};
    return use.useOn(target, slot).consumed;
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
        ServerPlayerGameMode mode(level, this, selectedSlot);
        if (createMenu)
          mode.openTrade = [this](AbstractVillager &merchant) { screens()->openTrade(merchant); };
        mode.openVehicle = [&](Entity &vehicle) {
          if (auto *menu = screens())
            return menu->openVehicle(vehicle);
          closeMenu(level);
          vehicleMenu_ = vehicle.id;
          mode.vehicleMenuEvent(vehicle, true);
          return true;
        };
        if (!target.isPlayer() && mode.interact(target, entity->location - target.position, slot == 40))
          return true;
      } else if (hit.hit && useBlock(level, hit, slot, held)) {
        return true;
      }
      if (held.empty() || !held.item() || isItemOnCooldown(held))
        continue;
      auto use = actions(level).useItem(slot);
      if (use.result.consumesAction()) {
        const int duration = use.charge ? 72000 : use.result.useDurationTicks;
        const auto &after = getInventoryItem(slot);
        if (duration > 0 && !after.empty())
          startUsingItem(slot == 40 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand,
                         after, duration);
        return true;
      }
    }
    return false;
  }

  WorldChunkManager *manager_;
  ChunkTicketPos chunk_{};
};

} // namespace tuff::carpet
