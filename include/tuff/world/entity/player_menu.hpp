#pragma once
#include "tuff/world/item/item_stack.hpp"
#include <algorithm>

namespace tuff {
struct ResolvedContainerView;
class ContainerEntity;
class ServerPlayer;
class World;

// AbstractContainerMenu.moveItemStackTo: merge matching stacks first, then
// empty slots. Both passes respect the requested direction and slot rules.
template<class Get, class Put, class Accept, class Limit>
void insertPlayerMenuRange(ItemStack &moving, int begin, int end, bool reverse,
                           Get get, Put put, Accept accept, Limit limit) {
  if (moving.empty())
    return;
  for (const bool empty : {false, true}) {
    for (int i = 0; i < end - begin && !moving.empty(); ++i) {
      const int s = reverse ? end - 1 - i : begin + i;
      if (!accept(s, moving))
        continue;
      ItemStack item = get(s);
      if (item.empty() != empty || (!empty && !item.isSameItemSameComponents(moving)))
        continue;
      if (empty) {
        item = moving;
        item.count = 0;
      }
      const int room = limit(s, empty ? moving : item) - item.count;
      const int add = std::min(room, moving.count);
      if (add <= 0)
        continue;
      item.count += add;
      moving.count -= add;
      put(s, std::move(item));
    }
  }
  if (moving.count <= 0)
    moving = {};
}

// Menu slots: container first, then the 27 main inventory slots and hotbar.
template<class Get, class Put, class Accept, class Limit>
bool quickMoveStorageSlot(int index, int count, Get get, Put put, Accept accept, Limit limit) {
  if (index < 0 || index >= count + 36)
    return false;
  auto moving = get(index);
  if (moving.empty())
    return false;
  const int before = moving.count;
  const bool out = index < count;
  insertPlayerMenuRange(moving, out ? count : 0, out ? count + 36 : count,
                        out, get, put, accept, limit);
  if (moving.count == before)
    return false;
  put(index, std::move(moving));
  return true;
}

bool quickMoveStorage(World &, ServerPlayer &, ResolvedContainerView &, int index);
bool quickMoveStorage(World &, ServerPlayer &, ContainerEntity &, int index);
} // namespace tuff
