#include "gui.hpp"
#include "inventory.hpp"
#include "game.hpp"
#include "../bridge/action.hpp"
#include "../bridge/gui.hpp"
#ifdef TUFF_INVENTORY_FIXTURE
#include "../tests/inventory_access.hpp"
#else
#include "access.hpp"
#endif
#include "tuff/network/session.hpp"
#include <algorithm>
#include <map>

namespace tuff::plugin {
namespace {
using net::Session;
using net::Writer;

struct Window {
  void *owner;
  Game *game;
  TpHandle viewer;
  uint64_t body, token;
  int cid, state;
  std::string plugin, title;
  std::vector<ItemStack> items;
};
// Session addresses are lookup keys only. All outgoing host calls resolve the
// current connection and body again. detachFromWorld removes the key.
thread_local std::map<Session *, Window> windows;
thread_local uint64_t serial;

class Wire final : private net::MenuController {
public:
  explicit Wire(Session &s)
      : MenuController(s.world(), &s, s.playerEntity()->position, s.playerEntity()->menus) {
    playerEntity_ = s.playerEntity();
    phase_ = s.phase();
  }
  bool busy() const { return openContainer_ || !carriedItem_.empty(); }
  void show(Writer screen) {
    invQuickCraftSlots_.clear();
    invQuickCraftMode_ = -1;
    invQuickCraftEvent_ = 0;
    send("open_screen", std::move(screen));
  }
  Writer content(const Window &w) {
    Writer out;
    out.varInt(w.cid);
    out.varInt(w.state);
    out.varInt(static_cast<int>(w.items.size()) + 36);
    for (const auto &item : w.items)
      stack(out, item);
    for (int i = 0; i < 36; ++i)
      stack(out, playerInventory()[(i + 9) % 36]);
    stack(out, carriedItem_);
    return out;
  }
  void publish(Writer out, bool offhand = false) {
    if (offhand) {
      Writer slot;
      slot.varInt(40);
      stack(slot, playerInventory()[40]);
      send("set_player_inventory", std::move(slot));
    }
    send("container_set_content", std::move(out));
  }
  void dismiss(int cid) {
    Writer out;
    out.varInt(cid);
    send("container_close", std::move(out));
  }
};

void describe(Action &a, const Window &w) {
  a.text = w.plugin;
  a.data = w.title;
  a.value = static_cast<double>(w.token);
  a.pos.x = w.cid;
}

using Iter = decltype(windows)::iterator;
void remove(Iter it, Session *s, unsigned reason) {
  // Unlink first. Sending can synchronously disconnect on backpressure, and
  // dispatching callbacks can retire a plugin.
  Window w = std::move(it->second);
  windows.erase(it);
  if (windows.empty())
    guiHooks = nullptr;
  if (!s || !s->playerEntity())
    return;
  if (reason != TP_GUI_CLIENT && reason != TP_GUI_DISCONNECT && !s->closed())
    Wire(*s).dismiss(w.cid);
  // Instance::retire has already entered Closing. Calling its listeners
  // now would report a fault and could deliver a stale token to a replacement.
  if (reason == TP_GUI_RETIRED)
    return;
  Action a(s->world(), s->playerEntity().get(), TP_GUI_CLOSE);
  if (a) {
    describe(a, w);
    a.flags = reason;
    a.finish(true);
  }
}

void detach(Session &s, bool disconnect) noexcept {
  auto it = windows.find(&s);
  if (it == windows.end())
    return;
  try {
    remove(it, &s, disconnect ? TP_GUI_DISCONNECT : TP_GUI_REPLACED);
  } catch (...) {
    // The window is already unlinked. Never interrupt session teardown.
  }
}

bool closePacket(Session &s, int cid) {
  auto it = windows.find(&s);
  if (it == windows.end())
    return false;
  if (it->second.cid == cid)
    remove(it, &s, TP_GUI_CLIENT);
  return true;
}

bool correct(Session &s) {
  auto it = windows.find(&s);
  if (it == windows.end())
    return false;
  Wire wire(s);
  wire.publish(wire.content(it->second), true);
  return true;
}

bool gesture(int input, int button, bool creative) {
  switch (input) {
    case 0: case 1: case 4: case 6: return button == 0 || button == 1;
    case 2: return (button >= 0 && button <= 8) || button == 40;
    case 3: return creative && button == 2;
    // QUICK_CRAFT requires a carried stack. This GUI never creates one.
    default: return false;
  }
}

bool click(Session &s, int cid, int state, int slot, int button, int input) {
  auto it = windows.find(&s);
  if (it == windows.end())
    return false;
  auto &w = it->second;
  if (cid != w.cid)
    return correct(s); // also suppress cid 0
  const auto player = s.playerEntity();
  if (!player || !player->isAlive() || s.openContainerId()) {
    detach(s, false);
    return true;
  }
  if (state != w.state || slot < 0 || size_t(slot) >= w.items.size() ||
      !gesture(input, button, player->creative))
    return correct(s);

  // Never apply client hashes, cursor predictions or slot deltas. Consume
  // the revision even on veto, so a replay cannot activate a button twice.
  w.state = (w.state + 1) & 0x7fff;
  Action a(s.world(), player.get(), TP_GUI_CLICK);
  describe(a, w);
  a.pos.y = slot;
  a.pos.z = button;
  a.flags = uint32_t(input);
  a.mutableFields = TP_EDIT_FLAGS;
  const bool ok = a.allow() && (a.flags & ~uint32_t(TP_GUI_DISMISS)) == uint32_t(input);
  const bool dismiss = ok && (a.flags & TP_GUI_DISMISS);
  a.finish(ok);
  it = windows.find(&s);
  if (it != windows.end() && it->second.cid == cid) {
    correct(s);
    it = windows.find(&s);
    if (dismiss && it != windows.end() && it->second.cid == cid)
      remove(it, &s, TP_GUI_CLICKED);
  }
  return true;
}
constexpr GuiHooks hooks{click, closePacket, correct, detach};

TpStatus fill(Window &w, uint32_t first, const TpItemStack *items, uint32_t count) {
  if (first > w.items.size() || count > w.items.size() - first || (!items && count))
    return TP_INVALID;
  for (uint32_t i = 0; i < count; ++i) {
    if (items[i].components.size > 8192)
      return TP_INVALID;
    if (auto rc = decodeInventoryItem(items + i, w.items[first + i]); rc != TP_OK)
      return rc;
  }
  return TP_OK;
}

TpStatus TP_CALL openGui(void *ctx, TpHandle viewer, TpString title, uint32_t rows,
                         const TpItemStack *items, uint32_t count, uint64_t *token) {
  return access(ctx, true, [&](Game &game, const std::string &plugin) -> TpStatus {
    if (!token || !rows || rows > 6 || !title.data || !title.size || title.size > 256)
      return TP_INVALID;
    auto *s = game.session(viewer);
    if (!s || s->phase() != net::Phase::Play || !s->playerEntity() ||
        !s->playerEntity()->isAlive())
      return TP_STALE;
    Wire wire(*s);
    if (wire.busy() || windows.contains(s))
      return TP_BUSY;
    // Native windows use 1..100. Protocol 775 uses VarInt window IDs.
    if (serial >= INT32_MAX - 100)
      return TP_BUSY;
    const auto id = ++serial;
    Window w{ctx, &game, viewer, game.bodyRevision(viewer), id, int(id + 100), 1,
             plugin, std::string(title.data, title.size), std::vector<ItemStack>(rows * 9)};
    if (auto rc = fill(w, 0, items, count); rc != TP_OK)
      return rc;
    Writer screen;
    screen.varInt(w.cid);
    screen.varInt(rows - 1); // MenuType.java GENERIC_9x1..GENERIC_9x6
    screen.u8(8);
    try {
      net::writeModifiedUtf8String(screen, w.title);
    } catch (const net::ProtocolError &) {
      return TP_INVALID;
    }
    auto content = wire.content(w);
    // Publish the key after open_screen, which retires any previous GUI.
    wire.show(std::move(screen));
    if (s->closed())
      return TP_STALE;
    windows.emplace(s, std::move(w));
    guiHooks = &hooks;
    wire.publish(std::move(content));
    if (s->closed())
      return TP_STALE;
    *token = id;
    return TP_OK;
  });
}

template<class F>
TpStatus visit(void *ctx, uint64_t token, bool writing, F fn) {
  return access(ctx, writing, [&](Game &game, const std::string &) -> TpStatus {
    auto it = std::find_if(windows.begin(), windows.end(), [&](const auto &entry) {
      const auto &w = entry.second;
      return w.token == token && w.owner == ctx && w.game == &game;
    });
    if (it == windows.end())
      return TP_STALE;
    auto &w = it->second;
    auto *s = game.session(w.viewer);
    if (!s || s != it->first || s->closed() || game.bodyRevision(w.viewer) != w.body)
      return TP_STALE;
    return fn(it, *s);
  });
}
TpStatus TP_CALL setGui(void *ctx, uint64_t token, uint32_t first,
                        const TpItemStack *items, uint32_t count) {
  return visit(ctx, token, true, [&](Iter it, Session &s) -> TpStatus {
    if (!count)
      return TP_INVALID;
    Window next = it->second;
    if (auto rc = fill(next, first, items, count); rc != TP_OK)
      return rc;
    next.state = (next.state + 1) & 0x7fff;
    Wire wire(s);
    auto content = wire.content(next);
    it->second = std::move(next);
    wire.publish(std::move(content));
    return s.closed() ? TP_STALE : TP_OK;
  });
}
TpStatus TP_CALL readGui(void *ctx, uint64_t token, uint32_t slot, TpItemStack *out,
                         char *buffer, uint32_t *capacity) {
  return visit(ctx, token, false, [&](Iter it, Session &) -> TpStatus {
    const auto &items = it->second.items;
    if (slot >= items.size())
      return TP_INVALID;
    return outputInventoryItem(items[slot], out, buffer, capacity);
  });
}
TpStatus TP_CALL closeGui(void *ctx, uint64_t token) {
  return visit(ctx, token, true, [](Iter it, Session &s) {
    remove(it, &s, TP_GUI_PLUGIN);
    return TP_OK;
  });
}
} // namespace

void installGui(TpGuiApi &api, Game &) {
  api = {{1, 0, sizeof(TpGuiApi)}, openGui, setGui, readGui, closeGui};
}

void releaseGui(void *ctx) noexcept {
  for (;;) {
    auto it = std::find_if(windows.begin(), windows.end(),
                           [ctx](const auto &e) { return e.second.owner == ctx; });
    if (it == windows.end())
      return;
    Session *s = nullptr;
    try {
      s = it->second.game->session(it->second.viewer);
    } catch (...) {}
    try {
      remove(it, s == it->first ? s : nullptr, TP_GUI_RETIRED);
    } catch (...) {}
  }
}
} // namespace tuff::plugin
