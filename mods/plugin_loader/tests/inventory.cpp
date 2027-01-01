#include "inventory_access.hpp"
#include "inventory.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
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
  w.string("Inventory");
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
void closeWindow(Session &s, const ProtocolData &data) {
  Writer w;
  w.varInt(s.openContainerId());
  s.receive(frame(data.packet("play", "serverbound", "container_close"), w.data));
  assert(!s.openContainerId());
  s.takeOutput();
}
bool packet(Session &s, int id) {
  bool found = false;
  for (auto &bytes : s.takeOutput()) {
    auto body = popFrame(bytes);
    assert(body);
    if (Reader(*body).varInt() == id)
      found = true;
  }
  return found;
}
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
  InventoryTestContext ctx{game, "one"};
  TpInventoryApi api{};
  installInventory(api, game);
  assert(api.header.size == sizeof(api));
  auto player = game.identity(online);
  TpInventoryView v{};
  assert(api.view(&ctx, player, &v) == TP_OK && v.kind == TP_MENU_PLAYER && v.slots == 46);
  TpItemStack empty{}, stone{borrow("minecraft:stone"), {}, 17, 1}, out{};
  char a[2048], b[2048], c[2048];
  uint32_t n = 0, equal = 0;
  assert(api.inspect(&ctx, &stone, &out, nullptr, &n) == TP_SHORT && n == 15);
  assert(api.inspect(&ctx, &stone, &out, a, &n) == TP_OK && out.max_stack == 64);
  auto patch = nbt::Tag::makeCompound();
  patch.put("minecraft:max_stack_size", nbt::Tag::makeInt(80));
  patch.put("other:extra", nbt::Tag::makeString("preserve"));
  auto bytes = nbt::writeNetworkAny(patch);
  auto custom = stone;
  custom.count = 77;
  custom.components = {reinterpret_cast<const char *>(bytes.data()), uint32_t(bytes.size())};
  n = sizeof(a);
  assert(api.inspect(&ctx, &custom, &out, a, &n) == TP_OK && out.max_stack == 80);
  assert(nbt::readNetworkAny({reinterpret_cast<const uint8_t *>(out.components.data),
                              out.components.size}) == patch);
  custom.count = 81;
  assert(api.inspect(&ctx, &custom, &out, a, &n) == TP_INVALID);
  custom.count = 77;
  --custom.components.size;
  assert(api.inspect(&ctx, &custom, &out, a, &n) == TP_INVALID);
  ++custom.components.size;
  assert(api.replace(&ctx, &v, TP_INV_PLAYER, 1, &empty, &custom) == TP_UNSUPPORTED);
  const TpString key = borrow("sample"), binary{"a\0b", 3};
  TpItemStack tagged{};
  n = sizeof(a);
  assert(api.data_set(&ctx, &stone, key, &binary, &tagged, a, &n) == TP_OK);
  assert(api.similar(&ctx, &stone, &tagged, &equal) == TP_OK && !equal);
  ctx.plugin = "two";
  n = sizeof(c);
  assert(api.data_get(&ctx, &tagged, key, c, &n) == TP_NOT_LOADED);
  ctx.plugin = "one";
  assert(api.data_get(&ctx, &tagged, key, c, &n) == TP_OK && n == 3 && c[1] == 0 && c[2] == 'b');
  n = sizeof(b);
  assert(api.data_set(&ctx, &tagged, key, nullptr, &out, b, &n) == TP_OK);
  assert(api.similar(&ctx, &stone, &out, &equal) == TP_OK && equal);
  ctx.writable = false;
  assert(api.replace(&ctx, &v, TP_INV_PLAYER, 1, &empty, &stone) == TP_DENIED);
  ctx.writable = true;
  assert(api.replace(&ctx, &v, TP_INV_PLAYER, 36, &empty, &stone) == TP_DENIED);
  assert(api.replace(&ctx, &v, TP_INV_PLAYER, 41, &empty, &stone) == TP_INVALID);
  assert(api.replace(&ctx, &v, TP_INV_CURSOR, 0, &empty, &stone) == TP_UNSUPPORTED);
  assert(api.replace(&ctx, &v, TP_INV_MENU, 37, &empty, &tagged) == TP_OK);
  assert(packet(s, data.playClientbound.setPlayerInventory));
  assert(api.replace(&ctx, &v, TP_INV_PLAYER, 1, &empty, &stone) == TP_CONFLICT);
  auto stored = s.inventory()[1];
  assert(stored.count == 17);
  auto saved = nbt::writeNetworkAny(encodeItemStackNbt(stored));
  assert(decodeItemStackNbt(nbt::readNetworkAny(saved)) == stored);
  Writer wire;
  writeItemStack(wire, data.registry, stored);
  Reader in(wire.data);
  assert(readItemStack(in, data.registry) == stored && in.empty());
  n = sizeof(b);
  assert(api.read(&ctx, &v, TP_INV_PLAYER, 1, &out, b, &n) == TP_OK);
  assert(api.similar(&ctx, &out, &tagged, &equal) == TP_OK && equal);

  auto click = [&](int slot, int button) {
    Writer w;
    w.varInt(s.openContainerId());
    w.varInt(1);
    w.i16(slot);
    w.u8(button);
    w.varInt(0);
    w.varInt(0);
    w.bool_(false);
    s.receive(frame(data.packet("play", "serverbound", "container_click"), w.data));
    s.takeOutput();
  };
  click(37, 1);
  assert(s.inventory()[1].count == 8 && s.carriedItem().count == 9);
  assert(api.view(&ctx, player, &v) == TP_OK);
  n = sizeof(b);
  assert(api.read(&ctx, &v, TP_INV_CURSOR, 0, &out, b, &n) == TP_OK && out.count == 9);
  assert(api.similar(&ctx, &out, &tagged, &equal) == TP_OK && equal);
  click(37, 0);
  assert(s.inventory()[1] == stored && s.carriedItem().empty());
  TpItemStack planks{borrow("minecraft:oak_planks"), {}, 4, 0}, ingredients{};
  n = sizeof(b);
  assert(api.data_set(&ctx, &planks, key, &binary, &ingredients, b, &n) == TP_OK);
  assert(api.view(&ctx, player, &v) == TP_OK);
  assert(api.replace(&ctx, &v, TP_INV_PLAYER, 2, &empty, &ingredients) == TP_OK);
  click(38, 0);
  for (int i = 1; i <= 4; ++i)
    click(i, 1);
  assert(s.carriedItem().empty());
  click(0, 0);
  assert(s.carriedItem() == itemStack("minecraft:crafting_table"));
  click(38, 0);
  assert(s.inventory()[2] == itemStack("minecraft:crafting_table"));

  const Pos left{4, 64, 6}, right{5, 64, 6};
  auto chest = Blocks::CHEST.defaultState().with("facing", "north");
  world.setBlock(left, chest.with("type", "left"), 2);
  world.setBlock(right, chest.with("type", "right"), 2);
  const Pos below{4, 63, 6};
  world.setBlock(below, Blocks::HOPPER.defaultState().with("facing", "down"), 3);
  for (int i = 0; i < 5; ++i)
    tickContainerBlockEntities(world);
  auto hopper = hopperEntityAt(world, below);
  assert(hopper);
  open(s, data, left, 1);
  assert(api.read(&ctx, &v, TP_INV_PLAYER, 1, &out, b, &n) == TP_STALE);
  assert(api.view(&ctx, player, &v) == TP_OK && v.kind == TP_MENU_DOUBLE && v.top_slots == 54);
  auto storage = resolveContainerView(world, left, false);
  auto signal = [&] { return containerComparatorSignal(world, left, world.getBlock(left)); };
  assert(signal() == 0);
  const auto wakes = world.diagnostics().containerTickStats.wakeups;
  assert(api.replace(&ctx, &v, TP_INV_MENU, 53, &empty, &tagged) == TP_OK);
  assert(storage.second->getItem(26) == stored && signal() == 1);
  assert(packet(s, data.playClientbound.containerSetContent));
  assert(api.replace(&ctx, &v, TP_INV_MENU, 53, &tagged, &empty) == TP_STALE);
  assert(api.view(&ctx, player, &v) == TP_OK);
  closeWindow(s, data);
  assert(api.replace(&ctx, &v, TP_INV_MENU, 53, &tagged, &empty) == TP_STALE);

  assert(world.diagnostics().containerTickStats.wakeups > wakes);
  tickContainerBlockEntities(world);
  assert(hopper->getItem(0).count == 1 && hopper->getItem(0).isSameItemSameComponents(stored));
  assert(storage.second->getItem(26).count == 16);

  const Pos ender{3, 64, 4};
  world.setBlock(ender, Blocks::ENDER_CHEST.defaultState(), 3);
  open(s, data, ender, 2);
  assert(api.view(&ctx, player, &v) == TP_OK && v.kind == TP_MENU_ENDER);
  assert(api.replace(&ctx, &v, TP_INV_MENU, 26, &empty, &tagged) == TP_OK);
  assert(s.playerEntity()->enderChestInventory()[26] == stored);
  assert(packet(s, data.playClientbound.containerSetContent));
  closeWindow(s, data);

  auto cart = std::make_shared<MinecartChest>(world, Vec3{5.5, 64, 4.5});
  world.addEntity(cart);
  Writer interact;
  interact.varInt(cart->id);
  interact.varInt(0);
  interact.u8(0);
  interact.bool_(false);
  s.receive(frame(data.packet("play", "serverbound", "interact"), interact.data));
  assert(api.view(&ctx, player, &v) == TP_OK && v.kind == TP_MENU_VEHICLE);
  s.takeOutput();
  assert(api.replace(&ctx, &v, TP_INV_MENU, 26, &empty, &tagged) == TP_OK);
  assert(cart->getContainerItem(26) == stored);
  assert(packet(s, data.playClientbound.containerSetContent));
  closeWindow(s, data);
  lifetime.reset();
  assert(api.view(&ctx, player, &v) == TP_STALE);
  std::cout << "inventory ABI, item codec, player, double chest and cart passed\n";
}
