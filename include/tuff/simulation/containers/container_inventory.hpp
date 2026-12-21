#pragma once
// Pure container inventory, stack math, chest pairing, and item placement
// rules (zero World / Entity / BlockEntity / tuff_core dependencies).
#include "tuff/core/pos.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_stack.hpp"

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace tuff::sim {

enum class ContainerKind : std::uint8_t {
  Chest = 0,
  TrappedChest = 1,
  Barrel = 2,
  ShulkerBox = 3,
  Hopper = 4,
  Dispenser = 5,
  Dropper = 6,
  Crafter = 7,
  Furnace = 8,
  BlastFurnace = 9,
  Smoker = 10,
  BrewingStand = 11,
  Unknown = 12,
};

struct ContainerSummary {
  bool empty = true;
  bool full = false;
  int occupied = 0;
  int fullCount = 0;
  int comparatorSignal = 0;
};

[[nodiscard]] int defaultSlotCountForContainerKind(ContainerKind kind) noexcept;
[[nodiscard]] ContainerKind
containerKindFromBlockState(const BlockState &state) noexcept;

[[nodiscard]] int containerEffectiveMaxStack(const ItemStack &stack,
                                             int containerMax = 99) noexcept;
[[nodiscard]] bool canMergeContainerItems(const ItemStack &a,
                                          const ItemStack &b) noexcept;

[[nodiscard]] ContainerSummary
computeContainerSummary(std::span<const ItemStack> items,
                        int containerMax = 99) noexcept;
[[nodiscard]] int
computeCompoundComparatorSignal(std::span<const ItemStack> first,
                                std::span<const ItemStack> second,
                                int containerMax = 99) noexcept;

[[nodiscard]] bool isShulkerBoxItem(const ItemStack &stack) noexcept;
[[nodiscard]] bool containerCanPlaceItemBasic(ContainerKind kind, int slot,
                                              const ItemStack &stack) noexcept;

[[nodiscard]] bool isCompostableItemId(std::string_view itemId) noexcept;
[[nodiscard]] float composterChanceForItem(std::string_view itemId) noexcept;

[[nodiscard]] bool isChestBlockState(const BlockState &state) noexcept;
[[nodiscard]] bool isCopperChestBlockState(const BlockState &state) noexcept;
[[nodiscard]] bool canChestsConnectStates(const BlockState &a,
                                          const BlockState &b) noexcept;
[[nodiscard]] Direction chestConnectedDir(const BlockState &state) noexcept;
[[nodiscard]] Pos chestConnectedPos(Pos pos, const BlockState &state) noexcept;

// Mutation primitives operate on a borrowed slot. The host owns dirty flags,
// disabled slots, recipe invalidation and notifications.
void assignContainerSlot(ItemStack &slot, const ItemStack &value, int limit);
ItemStack takeFromContainerSlot(ItemStack &slot, int amount);
ItemStack takeContainerSlot(ItemStack &slot);

struct ContainerInventory {
  ContainerKind kind = ContainerKind::Unknown;
  std::vector<ItemStack> items;
  std::uint64_t modCount = 1;
  std::uint16_t disabledSlotMask = 0;

  ContainerInventory() = default;
  explicit ContainerInventory(ContainerKind containerKind, int slotCount = -1);

  [[nodiscard]] int size() const noexcept {
    return static_cast<int>(items.size());
  }
  [[nodiscard]] int maxStackSize() const noexcept { return 99; }
  [[nodiscard]] int maxStackSize(const ItemStack &stack) const noexcept;
  [[nodiscard]] const ItemStack &getItem(int slot) const noexcept;
  void setItem(int slot, const ItemStack &stack);
  void restoreLoadedItem(int slot, ItemStack stack);
  ItemStack removeItem(int slot, int amount);
  ItemStack removeItemNoUpdate(int slot);
  void markMutated() noexcept;

  [[nodiscard]] bool isEmpty() const noexcept;
  [[nodiscard]] bool isInventoryFull() const noexcept;
  [[nodiscard]] int occupiedSlotCount() const noexcept;
  [[nodiscard]] int fullSlotCount() const noexcept;
  [[nodiscard]] int singleComparatorSignal() const noexcept;
  [[nodiscard]] bool canPlaceItem(int slot,
                                  const ItemStack &stack) const noexcept;

  [[nodiscard]] bool isSlotDisabled(int slot) const noexcept;
  [[nodiscard]] bool slotCanBeDisabled(int slot) const noexcept;
  void setSlotDisabled(int slot, bool disabled) noexcept;
  [[nodiscard]] int crafterAnalogSignal() const noexcept;

private:
  void refreshSummary() const noexcept;

  mutable std::uint64_t cachedSummaryMod_ = 0;
  mutable ContainerSummary cachedSummary_{};
};

} // namespace tuff::sim
