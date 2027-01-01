#include "inventory_access.hpp"
#include "gui.hpp"
#include "../bridge/action.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include <cassert>
#include <iostream>

using namespace tuff;
using namespace tuff::net;
using namespace tuff::plugin;

namespace {
void join(Session &s, const ProtocolData &data) {
  Writer w;
  w.varInt(775);
  w.string("localhost");
  w.i16(25565);
  w.varInt(2);
  s.receive(frame(0, w.data));
  w = {};
  w.string("GuiTest");
  w.raw(Uuid{});
  s.receive(frame(0, w.data));
  s.takeOutput();
  s.receive(frame(3, {}));
  s.takeOutput();
  w = {};
  w.varInt(0);
  s.receive(frame(7, w.data));
  s.takeOutput();
  s.receive(frame(3, {}));
  assert(s.phase() == Phase::Play);
  w = {};
  w.varInt(1);
  s.receive(frame(data.packet("play", "serverbound", "accept_teleportation"), w.data));
  s.takeOutput();
}
void open(Session &s, const ProtocolData &data, Pos pos, int seq) {
  Writer w;
  w.varInt(0);
  w.position(pos);
  w.varInt(int(Direction::Up));
  for (int i = 0; i < 3; ++i)
    w.f32(0.5f);
  w.bool_(false);
  w.bool_(false);
  w.varInt(seq);
  s.receive(frame(data.packet("play", "serverbound", "use_item_on"), w.data));
  assert(s.openContainerId());
  s.takeOutput();
}
struct Probe : ActionSink {
  int before{}, after{}, closes{};
  unsigned reason{}, edit{};
  bool veto{}, accepted{};
  uint64_t token{};
  void identify(Action &, Entity *e) override { assert(e); }
  bool decide(Action &a) override {
    assert(a.kind == TP_GUI_CLICK && a.pos.y == 0 && a.mutableFields == TP_EDIT_FLAGS);
    assert(a.text == "test.gui" && a.data == "Test" && a.value == double(token));
    ++before;
    a.flags |= edit;
    return !veto;
  }
  bool action(const Action &a, bool post, bool success) override {
    assert(post && a.text == "test.gui" && a.value == double(token));
    if (a.kind == TP_GUI_CLOSE) {
      assert(success);
      reason = a.flags;
      ++closes;
    } else {
      assert(a.kind == TP_GUI_CLICK);
      ++after;
      accepted = success;
    }
    return true;
  }
};
} // namespace

int main(int argc, char **argv) {
  assert(argc == 2);
  ProtocolData data(argv[1]);
  World world;
  world.loadChunk(0, 0);
  ServerOptions opts;
  opts.spawn = {4.5, 64, 4.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  opts.playerId = 2091;
  Session s(world, data, opts);
  join(s, data);
  auto lifetime = std::make_shared<int>(1);
  Online online{lifetime, &s};
  Game game([&] { return std::vector<Online>{online}; });
  InventoryTestContext ctx{game, "test.gui"}, other{game, "test.other"};
  TpGuiApi api{};
  installGui(api, game);
  assert(api.header.size == sizeof(api));
  auto player = game.identity(online);
  Probe probe;
  bindActions(world, &probe, (1ULL << TP_GUI_CLICK) | (1ULL << TP_GUI_CLOSE));
  TpItemStack stone{borrow("minecraft:stone"), {}, 17, 0}, out{};
  auto &token = probe.token;
  auto show = [&](int rows) {
    return api.open(&ctx, player, borrow("Test"), rows, &stone, 1, &token);
  };
  int cid = 0, state = 0;
  auto snapshot = [&](int rows, bool opening, int count) {
    bool shown = false, content = false;
    for (auto &bytes : s.takeOutput()) {
      auto frame = popFrame(bytes);
      assert(frame);
      Reader in(*frame);
      const int id = in.varInt();
      if (id == data.packet("play", "clientbound", "open_screen")) {
        cid = in.varInt();
        assert(cid > 100 && in.varInt() == rows - 1 && in.u8() == 8);
        assert(in.i16() == 4 && in.remaining() == 4);
        shown = true;
      } else if (id == data.playClientbound.containerSetContent) {
        assert(in.varInt() == cid);
        state = in.varInt();
        assert(in.varInt() == 9 * rows + 36);
        auto first = readItemStack(in, data.registry);
        assert(first.count == count && first.id() == "minecraft:stone");
        for (int i = 1; i < 9 * rows; ++i)
          assert(readItemStack(in, data.registry).empty());
        for (int i = 0; i < 36; ++i)
          assert(readItemStack(in, data.registry) == s.inventory()[(i + 9) % 36]);
        assert(readItemStack(in, data.registry).empty() && in.empty());
        content = true;
      }
    }
    assert(shown == opening && content && !s.closed());
  };
  auto receive = [&](const char *name, Writer &w) {
    s.receive(frame(data.packet("play", "serverbound", name), w.data));
    assert(!s.closed());
  };
  auto closePacket = [&](int id) {
    Writer w;
    w.varInt(id);
    receive("container_close", w);
  };
  auto click = [&](int id, int revision, int slot, int button, int input) {
    Writer w;
    w.varInt(id);
    w.varInt(revision);
    w.i16(slot);
    w.u8(button);
    w.varInt(input);
    w.varInt(1);
    w.i16(0);
    w.bool_(false);
    w.bool_(true); // forged carried hash
    w.varInt(1);
    w.varInt(99);
    w.varInt(0);
    w.varInt(0);
    receive("container_click", w);
  };
  auto closed = [&](unsigned reason) {
    assert((reason == TP_GUI_RETIRED || probe.reason == reason) &&
           api.close(&ctx, token) == TP_STALE);
    bool sent = false;
    for (auto &bytes : s.takeOutput()) {
      auto frame = popFrame(bytes);
      assert(frame);
      Reader in(*frame);
      if (in.varInt() == data.packet("play", "clientbound", "container_close")) {
        assert(in.varInt() == cid);
        sent = true;
      }
    }
    assert(sent == (reason != TP_GUI_CLIENT && reason != TP_GUI_DISCONNECT));
  };
  assert(show(0) == TP_INVALID && show(7) == TP_INVALID);
  assert(api.open(&ctx, player, {"\xff", 1}, 1, nullptr, 0, &token) == TP_INVALID);
  s.playerEntity()->menus->carriedItem = ItemStack(itemByName("minecraft:stone"), 3);
  assert(show(1) == TP_BUSY);
  s.playerEntity()->menus->carriedItem = {};
  s.playerEntity()->setInventoryItem(0, ItemStack(itemByName("minecraft:apple"), 3));
  const auto original = s.inventory();
  assert(show(1) == TP_OK && show(1) == TP_BUSY);
  snapshot(1, true, 17);
  assert(api.close(&other, token) == TP_STALE);
  assert(api.set(&ctx, token, 9, &stone, 1) == TP_INVALID);
  TpItemStack invalid[] = {{}, {borrow("minecraft:stone"), {}, 100, 0}};
  assert(api.set(&ctx, token, 0, invalid, 2) == TP_INVALID);
  uint32_t n = 0;
  char buf[128];
  assert(api.read(&ctx, token, 0, &out, nullptr, &n) == TP_SHORT);
  assert(api.read(&ctx, token, 0, &out, buf, &n) == TP_OK && out.count == 17);
  stone.count = 5;
  const int old = state;
  assert(api.set(&ctx, token, 0, &stone, 1) == TP_OK);
  snapshot(1, false, 5);
  assert(state != old);
  closePacket(0);
  click(0, state, 36, 0, 0);
  click(cid, old, 0, 0, 0);
  click(cid, state, 9, 0, 1);
  click(cid, state, -999, 0, 4);
  click(cid, state, 0, 9, 2);
  click(cid, state, 0, 1, 5);
  snapshot(1, false, 5);
  assert(!probe.before);
  probe.veto = true;
  probe.edit = TP_GUI_DISMISS;
  click(cid, state, 0, 0, 0);
  snapshot(1, false, 5);
  assert(probe.before == 1 && probe.after == 1 && !probe.accepted);
  probe.veto = false;
  probe.edit = 512;
  click(cid, state, 0, 0, 0);
  snapshot(1, false, 5);
  assert(probe.after == 2 && !probe.accepted);
  probe.edit = 0;
  for (auto [button, input] : {std::pair{0, 0}, {1, 1}, {8, 2}, {40, 2}, {1, 4}, {0, 6}}) {
    int seen = probe.before;
    click(cid, state, 0, button, input);
    click(cid, state, 0, button, input);
    snapshot(1, false, 5);
    assert(probe.accepted && probe.before == seen + 1 && probe.after == probe.before);
  }
  assert(original == s.inventory() && s.playerEntity()->menus->carriedItem.empty());
  closePacket(cid);
  closed(TP_GUI_CLIENT);
  uint64_t expired = token;
  int staleCid = cid;
  assert(show(6) == TP_OK);
  snapshot(6, true, 5);
  closePacket(staleCid);
  assert(api.close(&ctx, expired) == TP_STALE);
  probe.edit = TP_GUI_DISMISS;
  click(cid, state, 0, 1, 0);
  closed(TP_GUI_CLICKED);
  assert(show(3) == TP_OK);
  snapshot(3, true, 5);
  releaseGui(&other);
  releaseGui(&ctx);
  releaseGui(&ctx);
  closed(TP_GUI_RETIRED);
  assert(show(2) == TP_OK);
  snapshot(2, true, 5);
  assert(api.close(&ctx, token) == TP_OK);
  closed(TP_GUI_PLUGIN);
  assert(show(4) == TP_OK);
  snapshot(4, true, 5);
  Pos pos{4, 64, 5};
  world.setBlock(pos, Blocks::CHEST.defaultState(), 3);
  open(s, data, pos, 1);
  assert(probe.reason == TP_GUI_REPLACED && show(1) == TP_BUSY);
  closePacket(s.openContainerId());
  s.takeOutput();
  assert(show(5) == TP_OK);
  snapshot(5, true, 5);
  s.disconnect("done");
  closed(TP_GUI_DISCONNECT);
  assert(probe.closes == 5);
  bindActions(world, nullptr, 0);
  std::cout << "GUI 775 open/update/click/veto/isolation/close/retire passed\n";
}
