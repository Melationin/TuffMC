#pragma once
// Templated 26.1 Hopper transfer engine, sided slot transfer rules, item
// suction, and block callbacks (zero World / Entity / BlockEntity / tuff_core
// dependencies): shared identically by `World` and `FixedGridWorld`.
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/containers/container_inventory.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"
#include "tuff/simulation/shapes_core.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

namespace tuff::sim {

// ---------------------------------------------------------------------------
// Pure Geometry & Sided Slot Rules (Zero World Dependency)
// ---------------------------------------------------------------------------
inline constexpr Aabb hopperSuckAabbWorldSim(Pos pos) noexcept {
  // Hopper.SUCK_AABB = Block.column(16.0, 11.0, 32.0) -> [0, 11/16, 0, 1, 2, 1].
  return {static_cast<double>(pos.x),
          static_cast<double>(pos.y) + 11.0 / 16.0,
          static_cast<double>(pos.z),
          static_cast<double>(pos.x) + 1.0,
          static_cast<double>(pos.y) + 2.0,
          static_cast<double>(pos.z) + 1.0};
}

inline bool isFullCollisionShapeBlockSim(const BlockState &state) noexcept {
  if (state.isAir())
    return false;
  const VoxelShape &shape = collisionShape(state);
  if (shape.empty())
    return false;
  for (const auto &b : shape) {
    if (b.x0 <= 0.0 && b.y0 <= 0.0 && b.z0 <= 0.0 && b.x1 >= 16.0 &&
        b.y1 >= 16.0 && b.z1 >= 16.0)
      return true;
  }
  return false;
}

inline bool doesAboveBlockBlockHopperSuckSim(
    const BlockState &aboveState) noexcept {
  if (!isFullCollisionShapeBlockSim(aboveState))
    return false;
  // #minecraft:does_not_block_hoppers -> #minecraft:beehives.
  return !aboveState.is(Blocks::BEEHIVE) && !aboveState.is(Blocks::BEE_NEST);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool doesAboveBlockBlockHopperSuckT(const W &world,
                                           const BlockState &aboveState) {
  if (!isFullCollisionShapeBlockSim(aboveState))
    return false;
  if constexpr (requires { Traits::doesNotBlockHoppers(world, aboveState); }) {
    return !Traits::doesNotBlockHoppers(world, aboveState);
  } else {
    return doesAboveBlockBlockHopperSuckSim(aboveState);
  }
}

inline constexpr bool isFurnaceContainerKind(ContainerKind kind) noexcept {
  return kind == ContainerKind::Furnace ||
         kind == ContainerKind::BlastFurnace || kind == ContainerKind::Smoker;
}

inline constexpr bool canPlaceItemFromFaceForKind(ContainerKind kind, int slot,
                                                  Direction fromFace) noexcept {
  if (kind == ContainerKind::BrewingStand) {
    if (fromFace == Direction::Up) {
      if (slot != 3)
        return false;
    } else if (fromFace == Direction::Down) {
      if (slot < 0 || slot > 3)
        return false;
    } else {
      if (slot != 0 && slot != 1 && slot != 2 && slot != 4)
        return false;
    }
  } else if (isFurnaceContainerKind(kind)) {
    if (fromFace == Direction::Up) {
      if (slot != 0)
        return false;
    } else if (fromFace == Direction::Down) {
      if (slot != 1 && slot != 2)
        return false;
    } else {
      if (slot != 1)
        return false;
    }
  }
  return true;
}

inline bool canTakeItemFromFaceForKind(ContainerKind kind, int slot,
                                       const ItemStack &stack,
                                       Direction direction) noexcept {
  if (kind == ContainerKind::BrewingStand) {
    if (direction == Direction::Up)
      return slot == 3 && stack.is(Items::GLASS_BOTTLE);
    if (direction == Direction::Down) {
      if (slot < 0 || slot > 3)
        return false;
      return slot == 3 ? stack.is(Items::GLASS_BOTTLE) : true;
    }
    return slot == 0 || slot == 1 || slot == 2 || slot == 4;
  } else if (isFurnaceContainerKind(kind)) {
    if (direction == Direction::Down) {
      if (slot == 1)
        return stack.is(Items::WATER_BUCKET) || stack.is(Items::BUCKET);
      return slot == 2;
    }
    if (direction == Direction::Up)
      return slot == 0;
    return slot == 1;
  }
  return true;
}

inline bool canPlaceItemFromFaceSim(const ContainerInventory &dest, int slot,
                                    const ItemStack &stack,
                                    Direction fromFace) noexcept {
  return canPlaceItemFromFaceForKind(dest.kind, slot, fromFace) &&
         dest.canPlaceItem(slot, stack);
}

inline bool canTakeItemFromFaceSim(const ContainerInventory &src, int slot,
                                   const ItemStack &stack,
                                   Direction direction) noexcept {
  return canTakeItemFromFaceForKind(src.kind, slot, stack, direction);
}

namespace hopper_detail {

template <typename Fn>
inline void forEachSidedPlaceSlot(ContainerKind kind, int size,
                                  Direction fromFace, Fn &&fn) {
  if (isFurnaceContainerKind(kind)) {
    if (fromFace == Direction::Up) {
      fn(0);
    } else if (fromFace == Direction::Down) {
      static constexpr std::array<int, 2> kDownSlots{2, 1};
      for (int s : kDownSlots) {
        if (!fn(s))
          return;
      }
    } else {
      fn(1);
    }
    return;
  }
  if (kind == ContainerKind::BrewingStand) {
    if (fromFace == Direction::Up) {
      fn(3);
    } else if (fromFace == Direction::Down) {
      static constexpr std::array<int, 4> kDownSlots{0, 1, 2, 3};
      for (int s : kDownSlots) {
        if (!fn(s))
          return;
      }
    } else {
      static constexpr std::array<int, 4> kSideSlots{0, 1, 2, 4};
      for (int s : kSideSlots) {
        if (!fn(s))
          return;
      }
    }
    return;
  }
  for (int i = 0; i < size; ++i) {
    if (!fn(i))
      return;
  }
}

template <class Write>
bool insertIntoSlot(const ItemStack &existing, ItemStack &source, Write write) {
  if (source.empty() ||
      (!existing.empty() && !canMergeContainerItems(existing, source)))
    return false;
  const int count = existing.empty() ? 0 : existing.count;
  const ItemStack &base = existing.empty() ? source : existing;
  const int transfer = std::min(source.count, containerEffectiveMaxStack(base) - count);
  if (transfer <= 0)
    return false;
  ItemStack updated = base;
  updated.count = count + transfer;
  write(updated);
  source.count -= transfer;
  if (source.count <= 0)
    source = {};
  return true;
}

} // namespace hopper_detail

// Single inventories need no world or hopper handles. Compound views,
// cooldowns and watcher notifications remain in the host adapter below.
inline ItemStack insertFromFace(ContainerInventory &dest, ItemStack stack,
                                Direction face) {
  if (!stack.empty())
    hopper_detail::forEachSidedPlaceSlot(dest.kind, dest.size(), face, [&](int slot) {
      if (slot < dest.size() && canPlaceItemFromFaceSim(dest, slot, stack, face))
        hopper_detail::insertIntoSlot(dest.getItem(slot), stack,
            [&](const ItemStack &updated) { dest.setItem(slot, updated); });
      return !stack.empty();
    });
  return stack;
}

// ---------------------------------------------------------------------------
// Generic Container-View Transfer Templates
// ---------------------------------------------------------------------------
namespace hopper_detail {

// Keep the remainder in the caller across all slot attempts.
template <typename W, typename Traits>
inline void moveIntoSlot(W &world, typename Traits::HopperHandle *source,
                         typename Traits::ResolvedView &dest, ItemStack &stack,
                         int slot, Direction fromDirection) {
  using HopperHandle = typename Traits::HopperHandle;
  if (stack.empty())
    return;
  const int firstSize = Traits::viewFirstSize(dest);
  const int localSlot = slot < firstSize ? slot : slot - firstSize;
  if (!canPlaceItemFromFaceForKind(Traits::viewKindAtSlot(dest, slot),
                                   localSlot, fromDirection) ||
      !Traits::viewCanPlaceItem(dest, slot, stack)) {
    return;
  }

  const ItemStack &existing = Traits::viewGetItem(dest, slot);
  const bool wasEmptyDest = Traits::viewIsEmpty(dest);
  const bool moved = hopper_detail::insertIntoSlot(
      existing, stack, [&](const ItemStack &updated) {
        Traits::viewSetItem(world, dest, slot, updated);
      });

  if (moved) {
    if (wasEmptyDest) {
      if (HopperHandle *destHopper = Traits::viewAsSingleHopper(dest)) {
        if (!Traits::hopperIsOnCustomCooldown(*destHopper)) {
          int k = 0;
          if (source && Traits::hopperTickedGameTime(*destHopper) >=
                            Traits::hopperTickedGameTime(*source)) {
            k = 1;
          }
          Traits::setHopperCooldown(world, *destHopper, 8 - k);
        }
      }
    }
    Traits::viewSetChanged(world, dest);
  }
}

} // namespace hopper_detail

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack tryMoveInItemT(W &world, typename Traits::HopperHandle *source,
                                typename Traits::ResolvedView &dest,
                                ItemStack stack, int slot,
                                Direction fromDirection) {
  hopper_detail::moveIntoSlot<W, Traits>(world, source, dest, stack, slot,
                                         fromDirection);
  return stack;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline ItemStack addItemToResolvedT(W &world,
                                    typename Traits::HopperHandle *source,
                                    typename Traits::ResolvedView &dest,
                                    ItemStack stack, Direction fromDirection) {
  if (!Traits::viewValid(dest) || stack.empty())
    return stack;
  const int size = Traits::viewSize(dest);
  if (!Traits::viewHasSecond(dest)) {
    if (size <= 0)
      return stack;
    const ContainerKind kind = Traits::viewKindAtSlot(dest, 0);
    hopper_detail::forEachSidedPlaceSlot(kind, size, fromDirection, [&](int i) {
      if (i < size)
        hopper_detail::moveIntoSlot<W, Traits>(world, source, dest, stack, i,
                                               fromDirection);
      return !stack.empty();
    });
    return stack;
  }
  for (int i = 0; i < size && !stack.empty(); ++i) {
    hopper_detail::moveIntoSlot<W, Traits>(world, source, dest, stack, i,
                                           fromDirection);
  }
  return stack;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool isResolvedContainerFullT(
    W &world, const typename Traits::ResolvedView &view) {
  if (!Traits::viewValid(view))
    return true;
  if (Traits::viewIsFull(view)) {
    Traits::onCachedFullCheck(world);
    return true;
  }
  return false;
}

namespace hopper_detail {
// Only the receiving inventory differs. A moving hopper has no block entity,
// attached position, or block-hopper transfer cooldown.
template <class W, class Traits>
inline ItemStack receive(W &world, typename Traits::HopperHandle &dest,
                         ItemStack stack, Direction face,
                         typename Traits::ResolvedView *source = nullptr) {
  if constexpr (requires { Traits::receiveItem(world, dest, std::move(stack)); }) {
    return Traits::receiveItem(world, dest, std::move(stack));
  } else {
    auto view = Traits::viewForHopper(world, dest);
    if (!Traits::viewValid(view))
      return stack;
    return addItemToResolvedT<W, Traits>(
        world, source ? Traits::viewAsSingleHopper(*source) : nullptr, view,
        std::move(stack), face);
  }
}
} // namespace hopper_detail

template <typename W, typename Traits = ContainerWorldTraits<W>,
          typename ItemEnt>
inline bool addItemFromItemStackT(W &world, typename Traits::HopperHandle &dest,
                                  ItemEnt &itemEntity) {
  if (Traits::isItemEntityRemoved(itemEntity))
    return false;
  const ItemStack &curStack = Traits::itemEntityStack(itemEntity);
  if (curStack.empty())
    return false;
  const int origCount = curStack.count;
  ItemStack remainder = hopper_detail::receive<W, Traits>(
      world, dest, curStack, Direction::Up);
  if (remainder.empty()) {
    Traits::updateItemEntityStack(world, itemEntity, {}, true);
    return true;
  }
  if (remainder.count != origCount) {
    Traits::updateItemEntityStack(world, itemEntity, std::move(remainder),
                                  false);
  }
  return false;
}

// ---------------------------------------------------------------------------
// Core Hopper Operations
// ---------------------------------------------------------------------------
enum class HopperTickStatus : std::uint8_t {
  OnCooldown = 0,
  Moved = 1,
  NoOp = 2,
};

// Resolved inventories can run independently of block lookup, item entities,
// composters and loot tables. Keep re-entrancy checks after each mutation.
template <class W, class Traits = ContainerWorldTraits<W>>
bool pushToInventoryT(W &world, Pos pos, typename Traits::HopperHandle &self,
                      typename Traits::ResolvedView &dest, Direction fromDir) {
  if (!Traits::viewValid(dest))
    return false;
  Traits::viewUnpackLoot(world, dest, /*skipCrafter=*/true);
  if (!Traits::isContainerStillAt(world, pos, self))
    return false;
  if (isResolvedContainerFullT<W, Traits>(world, dest))
    return false;

  const int size = Traits::hopperSize(self);
  for (int slot = 0; slot < size; ++slot) {
    const ItemStack &slotStack = Traits::hopperGetItem(self, slot);
    if (slotStack.empty())
      continue;
    const ItemStack original = slotStack;
    ItemStack single = Traits::hopperRemoveItem(self, slot, 1);
    ItemStack remainder = addItemToResolvedT<W, Traits>(
        world, &self, dest, std::move(single), fromDir);
    if (!Traits::isContainerStillAt(world, pos, self))
      return false;
    if (remainder.empty()) {
      Traits::setHopperChanged(world, self);
      return true;
    }
    Traits::hopperSetItem(self, slot, original);
  }
  return false;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool hopperEjectItemsT(W &world, Pos pos,
                              typename Traits::HopperHandle &self) {
  const Direction facing = Traits::hopperFacing(self);
  const Pos targetPos = pos.relative(facing);
  const BlockState targetState = world.getBlock(targetPos);
  const Direction fromDir = opposite(facing);

  if (targetState.is(Blocks::COMPOSTER)) {
    if (fromDir == Direction::Up && composterAnalogSignal(targetState) < 7) {
      const int size = Traits::hopperSize(self);
      for (int slot = 0; slot < size; ++slot) {
        const ItemStack &s = Traits::hopperGetItem(self, slot);
        if (!s.empty() && isCompostableItemId(s.id())) {
          ItemStack taken = Traits::hopperRemoveItem(self, slot, 1);
          composterTryInsertItemT<W, Traits>(world, targetPos, targetState,
                                             taken);
          if (Traits::isContainerStillAt(world, pos, self))
            Traits::setHopperChanged(world, self);
          return true;
        }
      }
    }
    return false;
  }

  auto dest = Traits::resolveView(world, targetPos);
  if (!Traits::viewValid(dest)) {
    return Traits::tryEjectIntoExtraTargets(world, pos, self, targetPos,
                                            fromDir);
  }
  return pushToInventoryT<W, Traits>(world, pos, self, dest, fromDir);
}

namespace hopper_detail {
// A comparator two cells away can become reachable when the intervening
// block changes. Track both distances even while the path is open air.
inline constexpr std::array<Pos, 8> comparatorPositions(Pos pos) {
  std::array<Pos, 8> positions{};
  int i = 0;
  for (Direction d : {Direction::North, Direction::East, Direction::South,
                      Direction::West}) {
    const Pos next = pos.relative(d);
    positions[i++] = next;
    positions[i++] = next.relative(d);
  }
  return positions;
}

template <class W> bool hasNearbyComparator(const W &world, Pos pos) {
  for (Pos p : comparatorPositions(pos))
    if (world.isLoaded(p) && world.getBlock(p).is(Blocks::COMPARATOR))
      return true;
  return false;
}

enum class PullResult { Skip, Moved, Detached };

template <class W, class Traits>
PullResult pullNonEmptySlot(W &world, typename Traits::HopperHandle &dest,
                            typename Traits::ResolvedView &srcView, int slot,
                            Direction direction, const ItemStack &itemStack) {
  const int firstSize = Traits::viewFirstSize(srcView);
  const int localSlot = slot < firstSize ? slot : slot - firstSize;
  const auto kind = Traits::viewKindAtSlot(srcView, slot);
  if (!canTakeItemFromFaceForKind(kind, localSlot, itemStack, direction))
    return PullResult::Skip;

  const ItemStack original = itemStack;
  ItemStack single = Traits::viewRemoveItem(world, srcView, slot, 1);
  if (single.empty())
    return PullResult::Skip;
  // BaseContainerBlockEntity.removeItem notifies the owning half before the
  // insertion. A failed pull restores larger stacks in place, but uses the
  // notifying setItem when the slot was emptied.
  const bool chest =
      kind == ContainerKind::Chest || kind == ContainerKind::TrappedChest;
  const auto restore = [&] {
    Traits::viewRestoreItem(srcView, slot, original);
    if (chest && original.count == 1)
      Traits::viewSetHalfChanged(world, srcView, slot);
  };
  if (chest)
    Traits::viewSetHalfChanged(world, srcView, slot);
  ItemStack remainder = receive<W, Traits>(
      world, dest, std::move(single), Direction::Up, &srcView);
  if (!remainder.empty()) {
    restore();
    if (!Traits::isContainerStillAt(world, Traits::hopperPos(dest), dest))
      return PullResult::Detached;
    return PullResult::Skip;
  }

  // A committed pull calls CompoundContainer.setChanged (right then left),
  // even when a destination listener detached the receiving hopper.
  Traits::viewSetChanged(world, srcView);
  if (!Traits::isContainerStillAt(world, Traits::hopperPos(dest), dest))
    return PullResult::Detached;
  Traits::setHopperChanged(world, dest);
  return PullResult::Moved;
}

// Empty slots stay in the scan loop without entering the transfer path.
template <class W, class Traits>
inline PullResult pullSlot(W &world, typename Traits::HopperHandle &dest,
                           typename Traits::ResolvedView &srcView, int slot,
                           Direction direction) {
  const ItemStack &item = Traits::viewGetItem(srcView, slot);
  if (item.empty())
    return PullResult::Skip;
  return pullNonEmptySlot<W, Traits>(world, dest, srcView, slot, direction, item);
}
} // namespace hopper_detail

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool tryTakeInItemFromSlotT(W &world, typename Traits::HopperHandle &dest,
                                   typename Traits::ResolvedView &srcView,
                                   int slot, Direction direction) {
  return hopper_detail::pullSlot<W, Traits>(world, dest, srcView, slot, direction) ==
         hopper_detail::PullResult::Moved;
}

template <class W, class Traits = ContainerWorldTraits<W>>
bool pullFromInventoryT(W &world, typename Traits::HopperHandle &self,
                        typename Traits::ResolvedView &src) {
  if (!Traits::viewValid(src))
    return false;
  const Pos selfPos = Traits::hopperPos(self);
  Traits::viewUnpackLoot(world, src, /*skipCrafter=*/true);
  if (!Traits::isContainerStillAt(world, selfPos, self))
    return false;
  if (Traits::viewIsEmpty(src)) {
    Traits::onCachedEmptyCheck(world);
    return false;
  }
  // Furnace output precedes the fuel bucket, unlike ordinary slot order.
  const bool furnace = Traits::viewIsSingleFurnace(src);
  const int size = Traits::viewSize(src);
  const int count = furnace ? 2 : size;
  for (int i = 0; i < count; ++i) {
    const int slot = furnace ? 2 - i : i;
    if (slot >= size)
      continue;
    const auto result = hopper_detail::pullSlot<W, Traits>(
        world, self, src, slot, Direction::Down);
    if (result != hopper_detail::PullResult::Skip)
      return result == hopper_detail::PullResult::Moved;
  }
  // Only a rejected pull from a nonempty chest can require another attempt
  // without an inventory change. Locked, full and cooling hoppers never
  // enter this path.
  if constexpr (requires { Traits::onFailedChestPull(world, self, src); }) {
    const auto kind = Traits::viewKindAtSlot(src, 0);
    if (kind == ContainerKind::Chest || kind == ContainerKind::TrappedChest)
      Traits::onFailedChestPull(world, self, src);
  }
  return false;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline bool hopperSuckInItemsT(W &world, typename Traits::HopperHandle &self) {
  const Pos selfPos = Traits::hopperPos(self);
  const Pos abovePos = selfPos.relative(Direction::Up);
  const BlockState aboveState = world.getBlock(abovePos);

  if (aboveState.is(Blocks::COMPOSTER)) {
    ItemStack boneMeal =
        composterTryExtractBoneMealT<W, Traits>(world, abovePos, aboveState);
    if (!Traits::isContainerStillAt(world, selfPos, self))
      return false;
    if (!boneMeal.empty()) {
      ItemStack remainder = hopper_detail::receive<W, Traits>(
          world, self, std::move(boneMeal), Direction::Down);
      if (!Traits::isContainerStillAt(world, selfPos, self))
        return false;
      if (remainder.empty()) {
        Traits::setHopperChanged(world, self);
        return true;
      }
    }
    return false;
  }

  auto src = Traits::resolveView(world, abovePos);
  if (Traits::viewValid(src)) {
    return pullFromInventoryT<W, Traits>(world, self, src);
  }

  if (const std::optional<bool> extraResult =
          Traits::trySuckFromExtraTargets(world, self, abovePos)) {
    return *extraResult;
  }

  Aabb suckBox;
  if constexpr (requires { Traits::movingSuckBox(self); }) {
    // Only grid-aligned hoppers are blocked by a full collision shape.
    suckBox = Traits::movingSuckBox(self);
  } else {
    if (doesAboveBlockBlockHopperSuckT<W, Traits>(world, aboveState))
      return false;
    suckBox = hopperSuckAabbWorldSim(selfPos);
  }
  bool sucked = false;
  Traits::forEachItemEntityInAabb(
      world, suckBox, [&](auto &itemEntity) -> bool {
        if (addItemFromItemStackT<W, Traits>(world, self, itemEntity)) {
          sucked = true;
          return false;
        }
        return Traits::isContainerStillAt(world, selfPos, self);
      });
  return sucked;
}

template <typename W, typename Traits = ContainerWorldTraits<W>,
          typename Push, typename ActionFn>
inline bool runHopperTransfersT(W &world, Pos pos, const BlockState &state,
                                typename Traits::HopperHandle &self,
                                Push &&push, ActionFn &&suckAction) {
  if (Traits::hopperIsOnCooldown(self))
    return false;
  if (state.getView("enabled", "true") != "true")
    return false;
  Traits::unpackHopperLoot(world, self);
  if (!Traits::isContainerStillAt(world, pos, self))
    return false;

  bool changed = false;
  if (!Traits::hopperIsEmpty(self)) {
    changed = push();
    if (!Traits::isContainerStillAt(world, pos, self))
      return false;
  } else {
    Traits::onCachedEmptyCheck(world);
  }

  if (!Traits::hopperIsFull(self)) {
    changed |= std::forward<ActionFn>(suckAction)();
    if (!Traits::isContainerStillAt(world, pos, self))
      return false;
  } else {
    Traits::onCachedFullCheck(world);
  }

  if (changed) {
    Traits::setHopperCooldown(world, self, 8);
    Traits::setHopperChanged(world, self);
    return true;
  }
  return false;
}

// Both regular ticks and entity-inside transfers use the same host entry.
template <class W, class Traits>
inline bool ejectFromHopper(W &world, Pos pos, typename Traits::HopperHandle &self) {
  if constexpr (requires { Traits::ejectItems(world, pos, self); })
    return Traits::ejectItems(world, pos, self);
  else
    return hopperEjectItemsT<W, Traits>(world, pos, self);
}

template <class W, class Traits = ContainerWorldTraits<W>, class Action>
bool hopperTryMoveItemsT(W &world, Pos pos, const BlockState &state,
                         typename Traits::HopperHandle &self, Action &&suck) {
  return runHopperTransfersT<W, Traits>(
      world, pos, state, self,
      [&] { return ejectFromHopper<W, Traits>(world, pos, self); },
      std::forward<Action>(suck));
}

template <class W, class Traits, class Push, class Pull>
inline HopperTickStatus tickHopperTransfersT(
    W &world, Pos pos, const BlockState &state,
    typename Traits::HopperHandle &self, std::int64_t now, Push push, Pull pull) {
  Traits::setHopperFacing(
      self, directionFromString(state.getView("facing", "down")));
  Traits::setHopperCooldownNoWake(self, Traits::hopperCooldown(self) - 1);
  Traits::setHopperTickedGameTime(self, now);
  if (!Traits::hopperIsOnCooldown(self)) {
    Traits::setHopperCooldownNoWake(self, 0);
    const bool moved = runHopperTransfersT<W, Traits>(world, pos, state, self,
                                                      push, pull);
    return moved ? HopperTickStatus::Moved : HopperTickStatus::NoOp;
  }
  return HopperTickStatus::OnCooldown;
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline HopperTickStatus hopperPushItemsTickT(
    W &world, Pos pos, const BlockState &state,
    typename Traits::HopperHandle &self, std::int64_t now) {
  return tickHopperTransfersT<W, Traits>(
      world, pos, state, self, now,
      [&] { return ejectFromHopper<W, Traits>(world, pos, self); },
      [&] { return hopperSuckInItemsT<W, Traits>(world, self); });
}

// ---------------------------------------------------------------------------
// Hopper Block Callbacks & Pack Registration
// ---------------------------------------------------------------------------
inline BlockState hopperPlacementStateT(const BlockState &base,
                                        Direction clickedFace) {
  Direction placeFacing = opposite(clickedFace);
  if (placeFacing == Direction::Up)
    placeFacing = Direction::Down;
  return base.with("facing", directionName(placeFacing))
      .with("enabled", "true");
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void hopperCheckPoweredStateT(W &world, Pos pos,
                                     const BlockState &state) {
  const bool shouldBeEnabled = !world.hasNeighborSignal(pos);
  const bool currentlyEnabled = state.getView("enabled", "true") == "true";
  if (shouldBeEnabled != currentlyEnabled) {
    world.setBlock(
        pos, state.with("enabled", shouldBeEnabled ? "true" : "false"), 2);
  }
  if constexpr (requires {
                  Traits::onHopperPoweredChanged(world, pos, shouldBeEnabled);
                }) {
    Traits::onHopperPoweredChanged(world, pos, shouldBeEnabled);
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void hopperOnPlaceT(W &world, Pos pos, const BlockState &state,
                           const BlockState &oldState, bool) {
  Traits::ensureContainer(world, pos, state);
  if (!oldState.sameBlock(state))
    hopperCheckPoweredStateT<W, Traits>(world, pos, state);
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void hopperAffectRemovalT(W &world, Pos pos, const BlockState &state,
                                 bool) {
  Traits::updateNeighbourForOutputSignal(world, pos, state.block());
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void hopperNeighborChangedT(W &world, Pos pos, const BlockState &state,
                                   const BlockRef &, bool) {
  hopperCheckPoweredStateT<W, Traits>(world, pos, state);
  if constexpr (requires { Traits::wakeHopper(world, pos); }) {
    Traits::wakeHopper(world, pos);
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>, typename Ent>
inline void hopperEntityInsideT(W &world, Pos pos, const BlockState &state,
                                Ent &entity) {
  auto *itemEntity = Traits::asItemEntity(entity);
  if (!itemEntity || Traits::isItemEntityRemoved(*itemEntity) ||
      Traits::itemEntityStack(*itemEntity).empty()) {
    return;
  }
  auto hopper = Traits::hopperAt(world, pos);
  if (!hopper)
    return;
  if (entity.boundingBox().intersects(hopperSuckAabbWorldSim(pos))) {
    Traits::setHopperFacing(
        *hopper, directionFromString(state.getView("facing", "down")));
    Traits::wakeHopperHandle(world, *hopper);
    hopperTryMoveItemsT<W, Traits>(world, pos, state, *hopper, [&] {
      return addItemFromItemStackT<W, Traits>(world, *hopper, *itemEntity);
    });
  }
}

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void registerHopperBlockPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  auto beh = table.callbacksForRegistration(Blocks::HOPPER, mode);
  beh.onPlace = &hopperOnPlaceT<W, Traits>;
  beh.affectNeighborsAfterRemoval = &hopperAffectRemovalT<W, Traits>;
  beh.neighborChanged = &hopperNeighborChangedT<W, Traits>;
  beh.getAnalogOutputSignal = &detail::containerAnalogAdapter<W, Traits>;
  table.registerBlock(Blocks::HOPPER, beh, mode);
}

} // namespace tuff::sim
