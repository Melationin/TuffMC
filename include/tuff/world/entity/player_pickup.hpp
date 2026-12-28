#pragma once

#include "tuff/world/item/item_stack.hpp"
#include <algorithm>
#include <utility>

namespace tuff {
// Share insertion order while letting the owner publish changes to each slot.
template <typename Get, typename Put>
int insertPlayerPickup(const ItemStack &item, int selected, bool creative,
                       Get get, Put put) {
  if (item.empty())
    return 0;
  // Inventory.getSlotWithRemainingSpace: selected slot, offhand, main inventory.
  const int maxStack = std::clamp(item.maxStackSize(), 1, 99);
  int remaining = item.count;
  auto mergeAt = [&](int slot) {
    const auto &target = get(slot);
    if (remaining <= 0 || target.empty() || target.count >= maxStack ||
        !target.isSameItemSameComponents(item))
      return;
    ItemStack updated = target;
    const int add = std::min(remaining, maxStack - updated.count);
    updated.count += add;
    remaining -= add;
    put(slot, std::move(updated));
  };
  const bool damaged = item.isDamaged();
  if (!damaged && maxStack > 1) {
    mergeAt(selected);
    mergeAt(40);
    for (int slot = 0; slot < 36 && remaining > 0; ++slot)
      if (slot != selected)
        mergeAt(slot);
  }
  for (int slot = 0; slot < 36 && remaining > 0; ++slot) {
    if (!get(slot).empty())
      continue;
    ItemStack updated = item;
    updated.count = damaged ? remaining : std::min(remaining, maxStack);
    remaining -= updated.count;
    put(slot, std::move(updated));
  }
  // Inventory.add consumes any uninsertable remainder in creative mode.
  return creative ? item.count : item.count - remaining;
}
} // namespace tuff
