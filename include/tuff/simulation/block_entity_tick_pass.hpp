#pragma once

#include <cstddef>
#include <utility>
#include <vector>

namespace tuff::sim {

// Level.tickBlockEntities: append deferred registrations in insertion order.
// Entries can own slots or refer to slots in a separate owning list.
template <class List> void mergePendingTickers(List &active, List &pending) {
  if (pending.empty())
    return;
  active.reserve(active.size() + pending.size());
  for (auto &entry : pending)
    active.push_back(std::move(entry));
  pending.clear();
}

template <class Manager, class Dispatch, class After, class... Flags>
void tickBlockEntityPass(Manager &manager, Dispatch dispatch, After after,
                         Flags &...kindFlags) {
  auto &entries = manager.unifiedBlockEntityTickers;
  mergePendingTickers(entries, manager.pendingUnifiedBlockEntityTickers);

  // Registrations from either an individual ticker or the final observer
  // must go to pending lists. Always release every flag on exceptions.
  auto mark = [&](bool ticking) {
    manager.tickingUnifiedBlockEntities = ticking;
    ((kindFlags = ticking), ...);
  };
  struct Guard {
    decltype(mark) &set;
    ~Guard() { set(false); }
  } guard{mark};
  mark(true);
  const std::size_t count = entries.size();
  for (std::size_t i = 0; i < count; ++i)
    dispatch(entries[i]);
  after();
}

template <class List, class Dead>
void sweepTickers(List &active, List &pending, Dead dead) {
  std::erase_if(active, dead);
  std::erase_if(pending, dead);
}

// Remove non-owning entries before freeing slots, including slots created and
// removed in one pass that will never be merged into the active list.
template <class List> void sweepTickerSlots(List &active, List &pending) {
  sweepTickers(active, pending, [](const auto &slot) {
    return !slot || slot->removed;
  });
}

} // namespace tuff::sim
