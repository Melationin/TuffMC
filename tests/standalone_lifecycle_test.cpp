#include "tuff/simulation/block_entity_lifecycle.hpp"
#include "tuff/world/block/block.hpp"

#include <cassert>
#include <string>
#include <unordered_map>

using namespace tuff;

namespace {
struct Node {
  Pos pos;
  int type;
  BlockState cachedState = Blocks::AIR.defaultState();
  bool removed = false;
  bool loaded = false;
};

using Handle = std::shared_ptr<Node>;
struct Host {
  std::unordered_map<Pos, Handle, PosHash> cells;
  std::vector<sim::BlockEntityTicker<Host, Node>> ticks;
  std::string events;
  bool unloading = false;
  BlockState getBlock(Pos) const { return Blocks::BARREL.defaultState(); }
};

struct Descriptor {
  Handle (*create)(Pos, const BlockState &) = [](Pos pos, const BlockState &s) {
    return std::make_shared<Node>(Node{pos, 1, s});
  };
  void (*onLoaded)(Node &) = [](Node &node) { node.loaded = true; };
  void (*onAttach)(Host &, Node &) = [](Host &host, Node &node) {
    assert(!node.removed && host.cells.at(node.pos).get() == &node);
    host.events += node.loaded ? 'L' : 'A';
  };
  void (*onDetach)(Host &, Node &) = [](Host &host, Node &node) {
    assert(node.removed);
    if (host.unloading)
      for (const auto &entry : host.cells)
        assert(entry.second->removed);
    host.events += 'D';
  };
  void (*onBlockStateUpdated)(Host &, Pos, const BlockState &, const Handle &) =
      [](Host &host, Pos, const BlockState &s, const Handle &node) {
        assert(node->cachedState == s);
        host.events += 'S';
      };
  void (*notifyMutation)(Host &, Pos) = [](Host &host, Pos) { host.events += 'M'; };
  void (*registerTicker)(Host &, const Handle &) = nullptr;
  bool (*unregisterTicker)(Host &, Pos) = [](Host &host, Pos) {
    host.events += 'U';
    return true;
  };
  bool hasGenericTicker() const { return true; }
  void (*tickServer)(Host &, Pos, const BlockState &, Node &) =
      [](Host &host, Pos, const BlockState &, Node &) { host.events += 'T'; };
  void (*preRemoveSideEffects)(Host &, Pos, const BlockState &, Node &, bool) =
      [](Host &host, Pos, const BlockState &, Node &node, bool drops) {
        assert(!node.removed && !drops);
        host.events += 'P';
      };
};
} // namespace

int main() {
  Host host;
  Descriptor generic, custom;
  custom.registerTicker = [](Host &h, const Handle &) { h.events += 'C'; };
  auto describe = [&](int type) -> const Descriptor & {
    return type == 1 ? generic : custom;
  };
  const Pos p{1, 2, 3};
  using Mode = sim::BlockEntityInstall;
  auto install = [&](Handle node, Mode mode = Mode::Placed) {
    sim::installBlockEntity(host, host.cells[node->pos], node, describe, mode,
                            true, [&](const Handle &value) {
      sim::registerBlockEntityTicker(host, value, describe, [&](auto tick) {
        host.events += 'R';
        host.ticks.push_back(tick);
      });
    });
  };
  auto ensure = [&] {
    sim::ensureBlockEntity(host, host.cells, p, host.getBlock(p), 1, generic,
                           install);
  };
  ensure();
  auto first = host.cells.at(p);
  ensure();
  assert(host.events == "RAMS" && host.cells.at(p) == first);
  auto ready = [](Pos) { return true; };
  assert(sim::tickBlockEntity(host, host.ticks[0], ready));
  assert(host.events == "RAMST");
  host.events.clear();
  auto second = std::make_shared<Node>(Node{p, 1});
  install(second);
  assert(first->removed && second->cachedState == host.getBlock(p));
  assert(host.events == "DRAM");
  assert(!sim::tickBlockEntity(host, host.ticks[0], ready));

  host.events.clear();
  auto third = std::make_shared<Node>(Node{p, 2});
  install(third, Mode::Loaded);
  assert(host.events == "DUCL" && host.ticks.size() == 2);
  assert(second->removed && third->loaded && third->cachedState.isAir());
  host.events.clear();
  assert(sim::removeBlockEntity(host, host.cells, p, describe));
  assert(!sim::removeBlockEntity(host, host.cells, p, describe));
  assert(host.events == "DUM" && third->removed);
  host.events.clear();
  Node changed{p, 2};
  sim::removeForBlockChange(host, p, host.getBlock(p), changed, custom, false);
  assert(host.events == "UPDM" && changed.removed);

  install(first);
  install(std::make_shared<Node>(Node{{0, 0, 0}, 2}));
  host.events.clear();
  host.unloading = true;
  assert(sim::unloadBlockEntities(host, host.cells, describe));
  assert(host.events == "UUDD" && host.cells.empty());
  assert(!sim::unloadBlockEntities(host, host.cells, describe));
}
