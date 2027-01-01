#pragma once

#include <tuff_plugin/abi.h>
#include <array>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace tuff::plugin {
// One table per host, engine thread only. The host holds callback leases
// through dispatch and checks has() before constructing a borrowed event.
class Events {
  using Dispatch = std::function<TpStatus(uint64_t, TpEventFn, void *, const TpEvent &)>;
  struct Listener {
    uint64_t owner, token, order;
    uint32_t priority, flags;
    TpEventFn fn;
    void *user;
    bool operator<(const Listener &other) const;
  };
  using List = std::vector<Listener>;
  using Slot = std::shared_ptr<List>;
  static List &edit(Slot &slot);

  Dispatch dispatch_;
  std::array<Slot, TP_EVENT_LAST + 1> slots_{};
  std::unordered_map<uint64_t, uint64_t> order_;
  uint64_t next_ = 0;
  std::array<uint64_t, 8> actions_{};
  size_t depth_ = 0;

public:
  explicit Events(Dispatch dispatch);
  TpStatus add(uint64_t owner, uint32_t kind, uint32_t version, uint32_t priority,
               uint32_t flags, TpEventFn fn, void *user, uint64_t *token);
  TpStatus remove(uint64_t owner, uint64_t token);
  void revoke(uint64_t owner);
  // Call at the switch boundary before revoking the original generation.
  void replaceOrder(uint64_t oldOwner, uint64_t newOwner);
  bool has(uint32_t kind) const;
  bool emit(TpEvent event, uint64_t target = 0);
  size_t count(uint64_t owner) const;
};
} // namespace tuff::plugin
