#pragma once

#include "tuff/simulation/containers/hopper_core.hpp"

#include <memory>

namespace tuff::sim {

// Own both halves during callbacks. Position lookup still decides whether
// the hopper may continue after an observer changes the storage.
template <class Handle> struct InventoryView {
  Pos firstPos{};
  Pos secondPos{};
  std::shared_ptr<Handle> first;
  std::shared_ptr<Handle> second;

  [[nodiscard]] bool valid() const noexcept { return first != nullptr; }
  [[nodiscard]] int size() const noexcept {
    return (first ? first->inv.size() : 0) +
           (second ? second->inv.size() : 0);
  }
  [[nodiscard]] bool isEmpty() const noexcept {
    return (!first || first->inv.isEmpty()) &&
           (!second || second->inv.isEmpty());
  }
  [[nodiscard]] bool isInventoryFull() const noexcept {
    if (!first)
      return true;
    if (!second)
      return first->inv.isInventoryFull();
    return first->inv.isInventoryFull() && second->inv.isInventoryFull();
  }
  [[nodiscard]] const ItemStack &getItem(int index) const noexcept {
    static const ItemStack kEmpty{};
    if (!first || index < 0)
      return kEmpty;
    const int firstSize = first->inv.size();
    if (index < firstSize)
      return first->inv.getItem(index);
    if (second)
      return second->inv.getItem(index - firstSize);
    return kEmpty;
  }
};

// Minimal adapter for hosts storing ContainerInventory in their own records.
// A host may override slot writes to invalidate recipes or update timers.
template <class W, class Handle>
struct InventoryTransferTraits : ContainerWorldTraitsDefault<W> {
  using HopperHandle = Handle;
  using ResolvedView = InventoryView<Handle>;

  static bool isContainerStillAt(const W &world, Pos pos,
                                 const HopperHandle &h) noexcept {
    return !h.removed && world.containerAt(pos) == &h;
  }

  static std::shared_ptr<HopperHandle> hopperAt(W &world, Pos pos) noexcept {
    auto c = world.containerSharedAt(pos);
    return (c && c->inv.kind == ContainerKind::Hopper) ? std::move(c)
                                                       : nullptr;
  }

  static void unpackHopperLoot(W &, HopperHandle &) noexcept {}

  static Pos hopperPos(const HopperHandle &h) noexcept { return h.pos; }
  static Direction hopperFacing(const HopperHandle &h) noexcept {
    return h.hopperFacing;
  }
  static void setHopperFacing(HopperHandle &h, Direction dir) noexcept {
    h.hopperFacing = dir;
  }
  static int hopperSize(const HopperHandle &h) noexcept {
    return h.inv.size();
  }
  static const ItemStack &hopperGetItem(const HopperHandle &h,
                                        int slot) noexcept {
    return h.inv.getItem(slot);
  }
  static void hopperSetItem(HopperHandle &h, int slot, const ItemStack &stack) {
    h.inv.setItem(slot, stack);
  }
  static ItemStack hopperRemoveItem(HopperHandle &h, int slot, int amount) {
    return h.inv.removeItem(slot, amount);
  }
  static bool hopperIsEmpty(const HopperHandle &h) noexcept {
    return h.inv.isEmpty();
  }
  static bool hopperIsFull(const HopperHandle &h) noexcept {
    return h.inv.isInventoryFull();
  }
  static int hopperCooldown(const HopperHandle &h) noexcept {
    return h.transferCooldown;
  }
  static void setHopperCooldownNoWake(HopperHandle &h, int time) noexcept {
    h.transferCooldown = time;
  }
  static void setHopperCooldown(W &, HopperHandle &h, int time) noexcept {
    h.transferCooldown = time;
  }
  static bool hopperIsOnCooldown(const HopperHandle &h) noexcept {
    return h.transferCooldown > 0;
  }
  static bool hopperIsOnCustomCooldown(const HopperHandle &h) noexcept {
    return h.transferCooldown > 8;
  }
  static std::int64_t hopperTickedGameTime(const HopperHandle &h) noexcept {
    return h.tickedGameTime;
  }
  static void setHopperTickedGameTime(HopperHandle &h,
                                      std::int64_t now) noexcept {
    h.tickedGameTime = now;
  }
  static void setHopperChanged(W &world, HopperHandle &h) {
    world.setContainerChanged(h.pos);
  }
  static void wakeHopper(W &, Pos) noexcept {}
  static void wakeHopperHandle(W &, HopperHandle &) noexcept {}
  static void onHopperPoweredChanged(W &, Pos, bool) noexcept {}
  static void onCachedEmptyCheck(W &) noexcept {}
  static void onCachedFullCheck(W &) noexcept {}

  static ResolvedView resolveView(W &world, Pos pos) {
    if (!world.isLoaded(pos))
      return {};
    auto entity = world.containerSharedAt(pos);
    if (!entity || entity->removed)
      return {};
    const BlockState state = world.getBlock(pos);
    if (isChestBlockState(state)) {
      if (const auto partnerPos =
              resolveDoubleChestPartnerT<W, InventoryTransferTraits>(world, pos,
                                                                     state)) {
        if (world.isLoaded(*partnerPos)) {
          auto partner = world.containerSharedAt(*partnerPos);
          if (partner && !partner->removed && partner != entity) {
            if (state.getView("type", "single") == "right")
              return {pos, *partnerPos, std::move(entity), std::move(partner)};
            return {*partnerPos, pos, std::move(partner), std::move(entity)};
          }
        }
      }
    }
    return {pos, {}, std::move(entity), nullptr};
  }

  static ResolvedView viewForHopper(W &world, HopperHandle &h) noexcept {
    auto shared = world.containerSharedAt(h.pos);
    if (shared.get() != &h || h.removed)
      return {};
    return {h.pos, {}, std::move(shared), nullptr};
  }
  static bool viewValid(const ResolvedView &v) noexcept { return v.valid(); }
  static int viewSize(const ResolvedView &v) noexcept { return v.size(); }
  static int viewFirstSize(const ResolvedView &v) noexcept {
    return v.first ? v.first->inv.size() : 0;
  }
  static bool viewHasSecond(const ResolvedView &v) noexcept {
    return v.second != nullptr;
  }
  static bool viewIsEmpty(const ResolvedView &v) noexcept {
    return v.isEmpty();
  }
  static bool viewIsFull(const ResolvedView &v) noexcept {
    return v.isInventoryFull();
  }
  static bool viewIsSingleHopper(const ResolvedView &v) noexcept {
    return v.first && !v.second && v.first->inv.kind == ContainerKind::Hopper;
  }
  static HopperHandle *viewAsSingleHopper(ResolvedView &v) noexcept {
    return viewIsSingleHopper(v) ? v.first.get() : nullptr;
  }
  static bool viewIsSingleFurnace(const ResolvedView &v) noexcept {
    return v.first && !v.second && isFurnaceContainerKind(v.first->inv.kind);
  }
  static ContainerKind viewKindAtSlot(const ResolvedView &v,
                                      int slot) noexcept {
    if (!v.first || slot < 0)
      return ContainerKind::Unknown;
    const int firstSize = v.first->inv.size();
    if (slot < firstSize)
      return v.first->inv.kind;
    return v.second ? v.second->inv.kind : ContainerKind::Unknown;
  }
  static const ItemStack &viewGetItem(const ResolvedView &v,
                                      int slot) noexcept {
    return v.getItem(slot);
  }
  static bool viewCanPlaceItem(const ResolvedView &v, int slot,
                               const ItemStack &stack) noexcept {
    if (!v.first || slot < 0)
      return false;
    const int firstSize = v.first->inv.size();
    if (slot < firstSize)
      return v.first->inv.canPlaceItem(slot, stack);
    return v.second && v.second->inv.canPlaceItem(slot - firstSize, stack);
  }
  static void writeSlot(W &world, HopperHandle &entity, int slot,
                        const ItemStack &stack) {
    if constexpr (requires { world.setContainerSlotInternal(entity, slot, stack); })
      world.setContainerSlotInternal(entity, slot, stack);
    else
      entity.inv.setItem(slot, stack);
  }
  static void viewSetItem(W &world, ResolvedView &v, int slot,
                          const ItemStack &stack) {
    if (!v.first || slot < 0)
      return;
    const int firstSize = v.first->inv.size();
    if (slot < firstSize)
      writeSlot(world, *v.first, slot, stack);
    else if (v.second)
      writeSlot(world, *v.second, slot - firstSize, stack);
  }
  static ItemStack viewRemoveItem(W &, ResolvedView &v, int slot, int amount) {
    if (!v.first || slot < 0)
      return {};
    const int firstSize = v.first->inv.size();
    if (slot < firstSize)
      return v.first->inv.removeItem(slot, amount);
    return v.second ? v.second->inv.removeItem(slot - firstSize, amount)
                    : ItemStack{};
  }
  static void viewRestoreItem(ResolvedView &v, int slot,
                              const ItemStack &original) {
    if (!v.first || slot < 0)
      return;
    const int firstSize = v.first->inv.size();
    if (slot < firstSize)
      v.first->inv.setItem(slot, original);
    else if (v.second)
      v.second->inv.setItem(slot - firstSize, original);
  }
  static void viewSetChanged(W &world, ResolvedView &v) {
    if (v.first)
      world.setContainerChanged(v.firstPos);
    if (v.second)
      world.setContainerChanged(v.secondPos);
  }
  static void viewSetHalfChanged(W &world, ResolvedView &v, int slot) {
    if (!v.first || slot < 0)
      return;
    const int firstSize = v.first->inv.size();
    world.setContainerChanged(slot < firstSize ? v.firstPos : v.secondPos);
  }
  static void viewUnpackLoot(W &, const ResolvedView &, bool) noexcept {}
};

// Container-only tick. Resolve the input after the output callback so a
// replacement above the hopper is observed in the same tick.
template <class W, class Handle, class Traits = InventoryTransferTraits<W, Handle>>
HopperTickStatus tickInventoryHopper(W &world, const BlockState &state,
                                     Handle &self, std::int64_t now) {
  const Pos pos = Traits::hopperPos(self);
  const auto owner = Traits::viewForHopper(world, self);
  if (!Traits::viewValid(owner) || !Traits::isContainerStillAt(world, pos, self))
    return HopperTickStatus::NoOp;
  return tickHopperTransfersT<W, Traits>(
      world, pos, state, self, now,
      [&] {
        const Direction facing = Traits::hopperFacing(self);
        auto dest = Traits::resolveView(world, pos.relative(facing));
        return pushToInventoryT<W, Traits>(world, pos, self, dest, opposite(facing));
      },
      [&] {
        auto src = Traits::resolveView(world, pos.relative(Direction::Up));
        return pullFromInventoryT<W, Traits>(world, self, src);
      });
}

} // namespace tuff::sim
