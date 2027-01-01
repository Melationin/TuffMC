#include "hub.hpp"
#include "access.hpp"
#include "edits.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include <algorithm>
#include <iostream>

namespace tuff::plugin {
Hub::Hub(Game &g, std::filesystem::path path, std::vector<World *> worlds)
    : game(g), dir(std::move(path)),
      events([this](auto... args) { return dispatch(args...); }),
      worker([this](uint64_t owner, TpDoneFn fn, void *user, uint64_t id, TpStatus status, TpString out) {
        if (auto it = active.find(owner); it != active.end())
          it->second->complete(fn, user, id, status, out);
      }),
      services([this](uint64_t owner, TpServiceFn fn, void *user, TpString in,
                      char *out, uint32_t *size) -> TpStatus {
        auto it = active.find(owner);
        if (it == active.end()) return TP_STALE;
        return it->second->service(fn, user, in, out, size);
      }, [this](uint64_t owner, uint64_t proxy) { lost.emplace_back(owner, proxy); }),
      worlds_(std::move(worlds)) {
  for (auto *world : worlds_) g.worldHandle(*world);
}

Hub::~Hub() {
  if (boundMask_.any())
    for (auto *world : worlds_) bindActions(*world, nullptr, 0);
  if (bound_)
    for (auto *world : worlds_)
      bindMining(*world, nullptr);
}

void Hub::identify(Action &a, Entity *entity) {
  a.uuid = entity->uuid;
  a.pos = entity->blockPosition();
  if (auto *p = dynamic_cast<ServerPlayer *>(entity)) {
    a.actor = game.identity(*p);
    a.source = a.actor.host ? TP_PLAYER : p->isClientAuthoritative() ? TP_UNKNOWN : TP_FAKE;
  }
}

bool Hub::decide(Action &a) {
  struct Restore {
    Action *&slot;
    Action *old;
    ~Restore() { slot = old; }
  } restore{proposal_, proposal_};
  proposal_ = a.mutableFields ? &a : nullptr;
  return action(a, false, true);
}

static void snapshotFields(TpEvent &e, const Action &a) {
  std::copy(a.destination.begin(), a.destination.end(), e.destination);
  e.text = borrow(a.text);
  e.data = borrow(a.data);
  e.flags = a.flags;
  e.value = a.value;
}

bool Hub::action(const Action &a, bool after, bool success) {
  TpEvent e{};
  e.kind = a.kind;
  e.version = 1;
  e.source = a.source;
  e.actor = a.actor;
  e.world = game.worldHandle(a.world);
  e.dimension = borrow(a.world.dimensionId());
  e.action = a.id;
  if (a.kind == TP_PAYLOAD) {
    if (!a.actor.host || a.text.size() > 128 || a.data.size() > 32767) return true;
    auto &rate = channels_[a.actor.slot];
    const auto now = Clock::now();
    if (now - rate.start >= std::chrono::seconds(1)) rate = {now, 0};
    if (rate.count >= 64) return true;
    ++rate.count;
  }
  // Do not retain views into editable strings across listeners.
  if (!after && proposal_ == &a) {
    e.editable = a.mutableFields;
    // Routing happens before the per-listener snapshot. A GUI's immutable
    // owner is safe to borrow across callbacks; edits can only dismiss it.
    if (a.kind == TP_GUI_CLICK) e.text = borrow(a.text);
  }
  else snapshotFields(e, a);
  e.phase = after ? TP_AFTER : TP_BEFORE;
  e.readonly = after;
  e.result = success ? TP_OK : TP_DENIED;
  e.x = a.pos.x; e.y = a.pos.y; e.z = a.pos.z;
  std::copy(a.uuid.begin(), a.uuid.end(), e.uuid);
  return events.emit(e);
}

void Hub::sync() {
  ActionMask mask;
  for (uint32_t k = TP_INTERACT; k <= TP_EVENT_LAST; ++k)
    if (events.has(k)) mask.set(k);
  if (mask != boundMask_) {
    for (auto *world : worlds_) bindActions(*world, this, mask);
    boundMask_ = mask;
  }
  const bool need = !required.empty() || events.has(TP_BREAK_BEFORE) || events.has(TP_BREAK_AFTER);
  if (bound_ == need) return;
  bound_ = need;
  for (auto *world : worlds_)
    bindMining(*world, bound_ ? this : nullptr);
}

TpStatus Hub::dispatch(uint64_t owner, TpEventFn fn, void *user, const TpEvent &event) {
  auto it = active.find(owner);
  if (it == active.end()) return TP_STALE;
  auto &instance = *it->second;
  if ((event.kind == TP_GUI_CLICK || event.kind == TP_GUI_CLOSE) &&
      (!event.text.data || std::string_view(event.text.data, event.text.size) != instance.id()))
    return TP_OK;
  if (event.kind == TP_PAYLOAD) {
    std::string_view channel(event.text.data, event.text.size);
    const auto split = channel.find(':');
    if (split == channel.npos || channel.substr(0, split) != instance.id() ||
        split + 1 == channel.size() ||
        channel.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._/-", split + 1) != channel.npos)
      return TP_OK;
  }
  const auto start = Clock::now();
  BorrowScope lock;
  TpStatus result;
  if (proposal_ && proposal_->id == event.action && event.phase == TP_BEFORE) {
    TpEvent view = event;
    snapshotFields(view, *proposal_);
    Edits edits(*proposal_, view);
    auto *outer = std::exchange(instance.edits_, &edits);
    result = instance.event(fn, user, view);
    instance.edits_ = outer;
    if (result == TP_OK) edits.commit();
  } else {
    result = instance.event(fn, user, event);
  }
  const bool invalid = result != TP_OK && (result != TP_DENIED || event.readonly);
  record(instance, start, invalid ? TP_FAULT : result, "event", event.kind, event.action);
  if (invalid && required.contains(instance.id())) return TP_DENIED;
  return result;
}

void Hub::record(Instance &instance, Clock::time_point start, TpStatus status,
                 const char *phase, uint32_t event, uint64_t action) {
  using namespace std::chrono;
  const uint64_t us = duration_cast<microseconds>(Clock::now() - start).count();
  auto &m = stats[instance.id()];
  ++m.calls;
  m.maxUs = std::max(m.maxUs, us);
  m.slow += us >= 5000;
  if (event) {
    ++m.eventCalls[event];
    m.eventUs[event] += us;
  }
  if (status != TP_FAULT) return;
  if (required.contains(instance.id())) blocked.insert(instance.id());
  else failed.insert(instance.generation());
  // Log the first failure and powers of two for a persistently failing callback.
  ++m.faults;
  if ((m.faults & (m.faults - 1)) == 0)
    std::cerr << "PLUGIN FAULT " << phase << ' ' << instance.id() << " action=" << action
              << " version=" << instance.package_.version << " generation=" << instance.generation()
              << " status=" << status << std::endl;
}

void Hub::player(Online p, bool joining) {
  if (joining ? !joined_.insert(p.connection).second : !joined_.erase(p.connection))
    return;
  const auto kind = joining ? TP_JOIN : TP_LEAVE;
  if (!events.has(kind)) return;
  TpEvent e{};
  e.kind = kind;
  e.version = 1;
  e.source = TP_PLAYER;
  e.actor = game.identity(p);
  e.world = game.worldHandle(p.session->world());
  e.dimension = borrow(p.session->world().dimensionId());
  events.emit(e);
}

bool Hub::mining(uint32_t kind, World &world, ServerPlayer &player, Pos pos,
                 const BlockState &old, uint64_t action) {
  if (!events.has(kind)) return true;
  TpEvent e{};
  e.kind = kind;
  e.version = 1;
  e.action = action;
  e.actor = game.identity(player);
  e.source = e.actor.host ? TP_PLAYER : player.isClientAuthoritative() ? TP_UNKNOWN : TP_FAKE;
  e.dimension = borrow(world.dimensionId());
  e.world = game.worldHandle(world);
  e.block = borrow(old.name());
  e.x = pos.x; e.y = pos.y; e.z = pos.z;
  return events.emit(e);
}

bool Hub::before(World &w, ServerPlayer &p, Pos pos, const BlockState &old, uint64_t action) {
  return blocked.empty() && mining(TP_BREAK_BEFORE, w, p, pos, old, action) && blocked.empty();
}
void Hub::after(World &w, ServerPlayer &p, Pos pos, const BlockState &old, uint64_t action) {
  mining(TP_BREAK_AFTER, w, p, pos, old, action);
}

TpStatus Hub::reward(uint64_t owner, const TpEvent &e, uint32_t count) {
  if (e.source != TP_PLAYER) return TP_DENIED;
  if (!count || count > 64) return TP_INVALID;
  if (grants_.size() >= 4096) return TP_BUSY;
  for (auto it = grants_.rbegin(); it != grants_.rend() && it->action == e.action; ++it)
    if (it->owner == owner) return TP_CONFLICT;
  auto player = game.resolve(e.actor);
  if (!player || !player->lastWorldPtr()) return TP_STALE;
  grants_.push_back({owner, e.action, game.bodyRevision(e.actor), e.actor, player, player->lastWorldPtr(), {e.x,e.y,e.z}, count});
  return TP_OK;
}

void Hub::pump() {
  worker.pump();
  if (!lost.empty()) {
    std::vector<std::pair<uint64_t,uint64_t>> batch;
    batch.swap(lost);
    for (auto [owner, proxy] : batch) {
      if (!active.contains(owner) || !events.has(TP_SERVICE_LOST)) continue;
      TpEvent e{};
      e.kind = TP_SERVICE_LOST;
      e.version = 1;
      e.action = proxy;
      events.emit(e, owner);
    }
  }
  if (grants_.empty()) return;
  for (const auto &grant : grants_) {
    auto player = grant.body.lock();
    if (!active.contains(grant.owner) || !player || !player->isAlive() ||
        game.bodyRevision(grant.actor) != grant.revision ||
        player->lastWorldPtr() != grant.world || game.resolve(grant.actor) != player ||
        !player->onItemPickup) {
      ++expired;
      std::cerr << "PLUGIN STALE reward action=" << grant.action << std::endl;
      if (events.has(TP_REWARD_RESULT)) {
        TpEvent result{};
        result.kind = TP_REWARD_RESULT;
        result.version = 1;
        result.action = grant.action;
        result.source = TP_PLAYER;
        result.actor = grant.actor;
        result.result = TP_STALE;
        events.emit(result);
      }
      continue;
    }
    ItemStack stack(Items::APPLE, grant.count);
    // Creative insertion consumes uninsertable remainder. Report actual inventory
    // growth separately from consumption and never drop that remainder again.
    const auto inventory = [&] {
      int sum = 0;
      for (int i = 0; i < 41; ++i) {
        const auto &slot = player->getInventoryItem(i);
        if (!slot.empty() && slot.isSameItemSameComponents(stack)) sum += slot.count;
      }
      return sum;
    };
    int before = inventory();
    int consumed = player->onItemPickup(stack);
    int inserted = inventory() - before;
    int overflow = stack.count - consumed;
    if (overflow > 0) {
      stack.count = overflow;
      auto drop = std::make_shared<ItemEntity>(*grant.world, player->position, std::move(stack), Vec3{});
      drop->pickupDelay = 0;
      drop->setTarget(player->uuid);
      grant.world->addEntity(std::move(drop));
    }
    if (events.has(TP_REWARD_RESULT)) {
      TpEvent result{};
      result.kind = TP_REWARD_RESULT;
      result.version = 1;
      result.action = grant.action;
      result.source = TP_PLAYER;
      result.actor = grant.actor;
      result.inserted = inserted;
      result.overflow = overflow;
      result.result = TP_OK;
      events.emit(result);
    }
  }
  grants_.clear();
}
} // namespace tuff::plugin
