#include "events.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

namespace tuff::plugin {
namespace {
// Native host entry points only, synchronously on the engine thread.
// Phase and borrowed payload (in addition to kind/version/source):
struct Description {
  uint32_t kind, version;
  bool cancellable;
};
constexpr Description events[] = {
    {0, 0, false},
    {TP_JOIN, 1, false},          // after initialization: actor, dimension
    {TP_LEAVE, 1, false},         // before detach: actor, dimension
    {TP_BREAK_BEFORE, 1, true},   // after native checks: action, actor, dimension, xyz, block
    {TP_BREAK_AFTER, 1, false},   // successful removal: same action and old block
    {TP_REWARD_RESULT, 1, false}, // after grant: action, actor, inserted, overflow, result
    {TP_SERVICE_LOST, 1, false},  // service invalidation notification
    {TP_INTERACT, 1, true},
    {TP_PLACE, 1, true},
    {TP_BUCKET, 1, true},
    {TP_PICKUP, 1, true},
    {TP_DROP, 1, false},
    {TP_SPAWN, 1, false},
    {TP_REMOVE, 1, false},
    {TP_DAMAGE, 1, true},
    {TP_DEATH, 1, false},
    {TP_TELEPORT, 1, true},
    {TP_CHAT, 1, true},
    {TP_COMMAND, 1, true},
    {TP_PAYLOAD, 1, false},
    {TP_MENU_CLICK, 1, true},
    {TP_MENU_CLOSE, 1, false},
    {TP_MOVE, 1, true},
    {TP_SWING, 1, false},
    {TP_HELD_SLOT, 1, true},
    {TP_RESPAWN, 1, false},
    {TP_CHUNK_LOAD, 1, false},
    {TP_CHUNK_UNLOAD, 1, false},
    {TP_HAND_DROP, 1, true},
    {TP_SWAP_HANDS, 1, true},
    {TP_INTERACT_ENTITY, 1, true},
    {TP_ATTACK, 1, true},
    {TP_CREATIVE_SLOT, 1, true},
    {TP_SNEAK, 1, false},
    {TP_SPRINT, 1, false},
    {TP_FLIGHT, 1, false},
    {TP_BLOCK_CHANGE, 1, false},
    {TP_EXPLOSION, 1, false},
    {TP_WEATHER, 1, false},
    {TP_TRADE_SELECT, 1, false},
    {TP_GUI_CLICK, 1, true},
    {TP_GUI_CLOSE, 1, false},
    {TP_REDSTONE, 1, true},
    {TP_PISTON, 1, true},
    {TP_FLOW, 1, true},
    {TP_BLOCK_SET, 1, true},
    {TP_EXPLODE, 1, true},
    {TP_SPAWN_BEFORE, 1, true},
    {TP_DEATH_DROP, 1, true},
    {TP_CRAFT, 1, true},
    {TP_SMELT, 1, true},
    {TP_TRADE, 1, true},
    {TP_ENCHANT, 1, true},
    {TP_FUEL, 1, true},
    {TP_MOUNT, 1, true},
    {TP_DISMOUNT, 1, true},
    {TP_VEHICLE_MOVE, 1, false},
    {TP_HEAL, 1, true},
    {TP_RESURRECT, 1, true},
    {TP_COMBUST, 1, true},
    {TP_PROJECTILE_LAUNCH, 1, true},
    {TP_PROJECTILE_HIT, 1, true},
    {TP_SHOOT_BOW, 1, true},
    {TP_LIGHTNING, 1, true},
    {TP_THUNDER, 1, true},
    {TP_RAIN_TOGGLE, 1, true},
};
static_assert(std::size(events) == TP_EVENT_LAST + 1);

bool supported(uint32_t kind, uint32_t version) {
  return kind && kind < std::size(events) && events[kind].kind == kind &&
         events[kind].version == version;
}
} // namespace

Events::Events(Dispatch dispatch) : dispatch_(std::move(dispatch)) {}

bool Events::Listener::operator<(const Listener &other) const {
  return std::tie(priority, order, token) < std::tie(other.priority, other.order, other.token);
}

// Only copy when an in-flight emit still observes the previous list.
Events::List &Events::edit(Slot &slot) {
  if (!slot)
    slot = std::make_shared<List>();
  else if (slot.use_count() > 1)
    slot = std::make_shared<List>(*slot);
  return *slot;
}

TpStatus Events::add(uint64_t owner, uint32_t kind, uint32_t version, uint32_t priority,
                     uint32_t flags, TpEventFn fn, void *user, uint64_t *token) {
  if (!supported(kind, version))
    return TP_UNSUPPORTED;
  if (!owner || !fn || !token || priority > TP_MONITOR || (flags & ~uint32_t(TP_SKIP_CANCELLED)))
    return TP_INVALID;
  if (next_ == UINT64_MAX)
    return TP_BUSY;

  const auto id = ++next_;
  const auto order = order_.try_emplace(owner, id).first->second;
  Listener entry{owner, id, order, priority, flags, fn, user};
  auto &list = edit(slots_[kind]);
  list.insert(std::lower_bound(list.begin(), list.end(), entry), entry);
  *token = id;
  return TP_OK;
}

TpStatus Events::remove(uint64_t owner, uint64_t token) {
  for (auto &slot : slots_) {
    if (!slot)
      continue;
    const auto found = std::find_if(slot->begin(), slot->end(), [&](const Listener &l) {
      return l.owner == owner && l.token == token;
    });
    if (found != slot->end()) {
      const auto offset = found - slot->begin();
      auto &list = edit(slot);
      list.erase(list.begin() + offset);
      return TP_OK;
    }
  }
  return TP_STALE;
}

void Events::revoke(uint64_t owner) {
  const auto owned = [owner](const Listener &l) { return l.owner == owner; };
  for (auto &slot : slots_)
    if (slot && std::any_of(slot->begin(), slot->end(), owned))
      std::erase_if(edit(slot), owned);
  order_.erase(owner);
}

void Events::replaceOrder(uint64_t oldOwner, uint64_t newOwner) {
  const auto old = order_.find(oldOwner);
  if (old == order_.end() || oldOwner == newOwner)
    return;
  const auto order = old->second;
  order_[newOwner] = order;
  for (auto &slot : slots_) {
    if (!slot || slot->empty())
      continue;
    auto &list = edit(slot);
    for (auto &l : list)
      if (l.owner == newOwner)
        l.order = order;
    std::sort(list.begin(), list.end());
  }
}

size_t Events::count(uint64_t owner) const {
  size_t n = 0;
  for (const auto &slot : slots_)
    if (slot)
      n += std::count_if(slot->begin(), slot->end(),
                         [owner](const Listener &l) { return l.owner == owner; });
  return n;
}

bool Events::has(uint32_t kind) const {
  return kind < slots_.size() && slots_[kind] && !slots_[kind]->empty();
}

bool Events::emit(TpEvent event, uint64_t target) {
  if (!supported(event.kind, event.version))
    return false;
  const bool before = events[event.kind].cancellable && event.phase == TP_BEFORE;
  bool denied = before && event.cancelled;
  if (!has(event.kind))
    return !denied;

  // Never bypass protection on recursion. Read-only notifications have
  // no decision to change when their delivery is suppressed.
  const auto end = actions_.begin() + depth_;
  if (depth_ == actions_.size() ||
      (event.action && std::find(actions_.begin(), end, event.action) != end))
    return !before;
  actions_[depth_++] = event.action;
  struct Pop {
    size_t &depth;
    ~Pop() { --depth; }
  } pop{depth_};

  const auto snapshot = slots_[event.kind];
  for (const auto &l : *snapshot) {
    if (target && target != l.owner) continue;
    if (denied && (l.flags & TP_SKIP_CANCELLED))
      continue;
    auto view = event;
    view.cancelled = denied;
    view.priority = l.priority;
    const bool writable = before && !event.readonly && l.priority != TP_MONITOR;
    view.readonly = !writable;
    if (!writable || denied) view.editable = 0;
    const auto status = dispatch_(l.owner, l.fn, l.user, view);
    if (writable && status == TP_DENIED)
      denied = true;
  }
  return !denied;
}
} // namespace tuff::plugin
