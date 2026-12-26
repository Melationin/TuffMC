#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_transform.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/npc/merchant_offers.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

Bytes framePacket(int id, const Bytes &payload) {
  Writer inner;
  inner.varInt(id);
  inner.raw(payload);
  Writer outer;
  outer.varInt(static_cast<std::int32_t>(inner.data.size()));
  outer.raw(inner.data);
  return outer.data;
}

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    assert(body && bytes.empty());
    Reader in(*body);
    const int id = in.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(in.pos),
                  body->end());
    out.push_back({id, std::move(payload)});
  }
  return out;
}

void joinPlayer(Session &session, const ProtocolData &data,
                const std::string &name) {
  Writer out;
  out.varInt(775);
  out.string("localhost");
  out.i16(25565);
  out.varInt(2);
  session.receive(framePacket(0, out.data));

  out = {};
  out.string(name);
  out.raw(Uuid{});
  session.receive(framePacket(0, out.data));
  (void)drainPackets(session);

  session.receive(framePacket(3, {}));
  (void)drainPackets(session);

  out = {};
  out.varInt(0);
  session.receive(framePacket(7, out.data));
  (void)drainPackets(session);

  session.receive(framePacket(3, {}));
  require(session.phase() == Phase::Play, "session entered Play");
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(framePacket(
      data.packet("play", "serverbound", "accept_teleportation"), out.data));
  (void)drainPackets(session);
}

void prepareFlatStoneWorld(World &world, int chunkRadius = 1,
                           int floorY = 63) {
  for (int cx = -chunkRadius; cx <= chunkRadius; ++cx) {
    for (int cz = -chunkRadius; cz <= chunkRadius; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, floorY, cz * 16 + lz},
                         Blocks::STONE.defaultState(), 2);
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos,
                   Direction face, int hand = 0, int seq = 1) {
  Writer w;
  w.varInt(hand);
  w.position(pos);
  w.varInt(static_cast<int>(face));
  w.f32(0.5f);
  w.f32(0.5f);
  w.f32(0.5f);
  w.bool_(false);
  w.bool_(false);
  w.varInt(seq);
  session.receive(
      framePacket(data.packet("play", "serverbound", "use_item_on"), w.data));
}

void sendPlayerCommand(Session &session, const ProtocolData &data, int entityId,
                       int action, int param = 0) {
  Writer w;
  w.varInt(entityId);
  w.varInt(action);
  w.varInt(param);
  session.receive(framePacket(
      data.packet("play", "serverbound", "player_command"), w.data));
}

void sendInteractEntity(Session &session, const ProtocolData &data,
                        int entityId, int hand = 0, bool sneaking = false) {
  Writer w;
  w.varInt(entityId);
  w.varInt(hand);
  w.u8(0); // lpVector(Vec3::ZERO)
  w.bool_(sneaking);
  session.receive(
      framePacket(data.packet("play", "serverbound", "interact"), w.data));
}

void sendClick(Session &session, const ProtocolData &data, int cid, int slot,
               int btn, int mode, int stateId = 1) {
  Writer w;
  w.varInt(cid);
  w.varInt(stateId);
  w.i16(static_cast<std::int16_t>(slot));
  w.u8(static_cast<std::uint8_t>(btn));
  w.varInt(mode);
  w.varInt(0);
  w.bool_(false);
  session.receive(framePacket(
      data.packet("play", "serverbound", "container_click"), w.data));
}

void sendCloseContainer(Session &session, const ProtocolData &data, int cid) {
  Writer w;
  w.varInt(cid);
  session.receive(framePacket(
      data.packet("play", "serverbound", "container_close"), w.data));
}

// ---------------------------------------------------------------------------
// 1. Protocol 775 Session TODOs
// ---------------------------------------------------------------------------

void testBlockInteractionRange(const ProtocolData &data) {
  World world;
  prepareFlatStoneWorld(world, 1, 63);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.viewDistance = 2;
  opts.playerId = 101;
  opts.spawnPlayerEntity = true;

  Session session(world, data, opts);
  joinPlayer(session, data, "RangeTester");
  auto sp = session.playerEntity();
  require(sp != nullptr, "player entity spawned");

  // Survival default 4.5 vs Creative 5.0 via AttributeId::BlockInteractionRange.
  session.setGameMode(0);
  require(std::abs(sp->attributeValue(AttributeId::BlockInteractionRange) -
                   4.5) < 1e-6,
          "survival block_interaction_range must be 4.5");
  session.setGameMode(1);
  require(std::abs(sp->attributeValue(AttributeId::BlockInteractionRange) -
                   5.0) < 1e-6,
          "creative block_interaction_range must be 5.0");

  // Block placement gated by BLOCK_INTERACTION_RANGE attribute.
  session.setGameMode(0);
  sp->setInventoryItem(0, itemStack("minecraft:stone", 16));
  sendUseItemOn(session, data, {10, 63, 4}, Direction::Up, 0, 1);
  require(world.getBlock({10, 64, 4}).is(Blocks::AIR),
          "survival 4.5 range rejects block placement ~6.3 blocks away");

  sp->attributes().setBaseValue(AttributeId::BlockInteractionRange, 10.0);
  require(std::abs(sp->attributeValue(AttributeId::BlockInteractionRange) -
                   10.0) < 1e-6,
          "attribute base value override applies");
  sendUseItemOn(session, data, {10, 63, 4}, Direction::Up, 0, 2);
  require(world.getBlock({10, 64, 4}).is(Blocks::STONE),
          "increased BLOCK_INTERACTION_RANGE allows distant placement");

  // Container distance check uses BLOCK_INTERACTION_RANGE + 4.0:
  // Survival (4.5 -> 8.5) closes at x=13.55; Creative (5.0 -> 9.0) stays open at x=13.55.
  sp->attributes().setBaseValue(AttributeId::BlockInteractionRange, 4.5);
  world.setBlock({4, 64, 4}, Blocks::CHEST.defaultState(), 3);
  sp->noPhysics = true;
  session.setGameMode(1);
  sendUseItemOn(session, data, {4, 64, 4}, Direction::Up, 0, 3);
  const int cid = session.openContainerId();
  require(cid > 0, "chest opened in creative");
  {
    Writer mw;
    mw.f64(13.55);
    mw.f64(64.0);
    mw.f64(4.5);
    mw.u8(1);
    session.receive(framePacket(
        data.packet("play", "serverbound", "move_player_pos"), mw.data));
  }
  world.tick();
  session.tick();
  require(session.openContainerId() == cid,
          "creative 5.0+4.0=9.0 keeps chest open at distance 8.55");
  session.setGameMode(0);
  world.tick();
  session.tick();
  require(session.openContainerId() == 0,
          "survival 4.5+4.0=8.5 auto-closes chest at distance 8.55");
}

void testWanderingTraderRightClickTrading(const ProtocolData &data) {
  World world;
  prepareFlatStoneWorld(world, 1, 63);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.viewDistance = 2;
  opts.playerId = 102;
  opts.spawnPlayerEntity = true;

  Session session(world, data, opts);
  joinPlayer(session, data, "TraderTester");
  session.setGameMode(0);
  auto sp = session.playerEntity();
  require(sp != nullptr, "player entity spawned");

  auto trader = std::make_shared<WanderingTrader>();
  trader->setPos({5.5, 64.0, 4.5});
  world.addEntity(trader);
  session.tick();
  (void)drainPackets(session);

  sendInteractEntity(session, data, trader->id, 0, false);
  const auto packets = drainPackets(session);
  const int openScreenId = data.packet("play", "clientbound", "open_screen");
  const int merchantOffersId =
      data.packet("play", "clientbound", "merchant_offers");
  bool sawOpen = false;
  bool sawOffers = false;
  for (const auto &pkt : packets) {
    if (pkt.id == openScreenId)
      sawOpen = true;
    else if (pkt.id == merchantOffersId)
      sawOffers = true;
  }
  require(sawOpen && sawOffers,
          "right-click WanderingTrader opens merchant screen & sends offers");
  require(trader->isTrading() && trader->getTradingPlayer().get() == sp.get(),
          "open merchant resolves to WanderingTrader");
  const int cid = session.openContainerId();
  require(cid > 0, "merchant container id assigned");

  // Locate an offer costing emeralds (all uncommon/common trades cost emerald).
  auto &offers = trader->getOffers(world).offers;
  require(offers.size() == 9,
          "wandering trader populates 2+2+5 offers (got " +
              std::to_string(offers.size()) + ")");
  int emeraldOfferIdx = -1;
  for (std::size_t i = 0; i < offers.size(); ++i) {
    if (offers[i].baseCostA.is(Items::EMERALD)) {
      emeraldOfferIdx = static_cast<int>(i);
      break;
    }
  }
  require(emeraldOfferIdx >= 0, "found emerald-priced wandering trader offer");

  // Put 64 emeralds in hotbar slot 0 (menu slot 30), select trade, execute.
  sp->setInventoryItem(0, itemStack("minecraft:emerald", 64));
  session.setGameMode(1);
  // Resync creative slot 36 (hotbar 0) so Session::inventory_ matches.
  Writer cw;
  cw.i16(36);
  cw.varInt(64);
  cw.varInt(data.registry.itemId("minecraft:emerald"));
  cw.varInt(0);
  cw.varInt(0);
  session.receive(framePacket(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cw.data));
  session.setGameMode(0);

  Writer sel;
  sel.varInt(emeraldOfferIdx);
  session.receive(
      framePacket(data.packet("play", "serverbound", "select_trade"), sel.data));
  sendClick(session, data, cid, 30, 0, 1); // quick-move emerald into slot 0
  sendClick(session, data, cid, 2, 0, 0);  // pick up trade result
  require(session.carriedItem().isSameItem(
              offers[static_cast<std::size_t>(emeraldOfferIdx)].result),
          "trading with WanderingTrader yields offer result item");
  require(offers[static_cast<std::size_t>(emeraldOfferIdx)].uses == 1,
          "wandering trader offer usage incremented");
  sendCloseContainer(session, data, cid);
  require(!trader->isTrading(), "closing menu clears WanderingTrader customer");
}

void testMountJumpAndOpenInventory(const ProtocolData &data) {
  World world;
  prepareFlatStoneWorld(world, 1, 63);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.viewDistance = 2;
  opts.playerId = 103;
  opts.spawnPlayerEntity = true;

  Session session(world, data, opts);
  joinPlayer(session, data, "RiderTester");
  session.setGameMode(0);
  auto sp = session.playerEntity();
  require(sp != nullptr, "player entity spawned");

  // 1. Mule: jump power scaling (0..100 -> 0.4..1.0), stop jump, open horse inventory.
  auto mule = std::make_shared<Mule>();
  mule->setPos({4.5, 64.0, 4.5});
  mule->setTamed(true);
  mule->setChest(true);
  mule->setItemSlot(EquipmentSlot::Saddle, itemStack("minecraft:saddle", 1));
  mule->onGround = true;
  world.addEntity(mule);
  require(sp->startRiding(*mule, true), "player rides mule");

  sendPlayerCommand(session, data, sp->id, 3, 0); // power 0 -> scale 0.4
  const double lowJumpY = mule->deltaMovement.y;
  require(lowJumpY > 0.0 && mule->isStanding(),
          "START_RIDING_JUMP power=0 triggers horse jump & standing");

  mule->onGround = true;
  mule->deltaMovement.y = 0.0;
  sendPlayerCommand(session, data, sp->id, 3, 100); // power 100 -> scale 1.0
  const double highJumpY = mule->deltaMovement.y;
  require(highJumpY > lowJumpY * 1.8,
          "START_RIDING_JUMP power=100 scales stronger than power=0");

  sendPlayerCommand(session, data, sp->id, 4, 0); // STOP_RIDING_JUMP
  require(!mule->isStanding(), "STOP_RIDING_JUMP clears horse standing state");

  (void)drainPackets(session);
  sendPlayerCommand(session, data, sp->id, 5, 0); // OPEN_INVENTORY
  const int mountOpenId =
      data.packet("play", "clientbound", "mount_screen_open");
  bool sawMountOpen = false;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == mountOpenId)
      sawMountOpen = true;
  }
  require(sawMountOpen && session.openContainerId() > 0,
          "OPEN_INVENTORY on tamed mule emits mount_screen_open");
  // Place apple in player hotbar 0 via creative slot then click into mule chest slot 2.
  const int muleCid = session.openContainerId();
  session.setGameMode(1);
  Writer cw;
  cw.i16(36);
  cw.varInt(3);
  cw.varInt(data.registry.itemId("minecraft:apple"));
  cw.varInt(0);
  cw.varInt(0);
  session.receive(framePacket(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cw.data));
  session.setGameMode(0);
  // Mule with chest: 2 + 15 = 17 ext slots -> hotbar 0 is slot 17 + 27 = 44.
  sendClick(session, data, muleCid, 44, 0, 0); // pick up apples
  sendClick(session, data, muleCid, 2, 0, 0);  // put in mule chest[0]
  sendCloseContainer(session, data, muleCid);
  require(!mule->chestInventory().empty() &&
              mule->chestInventory()[0].is(Items::APPLE) &&
              mule->chestInventory()[0].count == 3,
          "mule chest inventory persisted via mount menu click");
  sp->stopRiding();

  // 2. CamelHusk: dash jump on action 3.
  auto camel = std::make_shared<CamelHusk>();
  camel->setPos({6.5, 64.0, 4.5});
  camel->setTamed(true);
  camel->setItemSlot(EquipmentSlot::Saddle, itemStack("minecraft:saddle", 1));
  camel->onGround = true;
  world.addEntity(camel);
  require(sp->startRiding(*camel, true), "player rides camel_husk");
  sendPlayerCommand(session, data, sp->id, 3, 95);
  require(camel->isDashing() && camel->dashCooldown() > 0 &&
              camel->deltaMovement.y > 0.0,
          "START_RIDING_JUMP on CamelHusk triggers executeDashJump");
  sp->stopRiding();

  // 3. ChestBoat: action 5 opens generic_9x3 & saves contents.
  auto boat = std::make_shared<ChestBoat>(world, Vec3{8.5, 64.0, 4.5});
  world.addEntity(boat);
  require(sp->startRiding(*boat, true), "player rides chest_boat");
  (void)drainPackets(session);
  sendPlayerCommand(session, data, sp->id, 5, 0);
  const int openScreenId = data.packet("play", "clientbound", "open_screen");
  bool sawBoatOpen = false;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == openScreenId)
      sawBoatOpen = true;
  }
  require(sawBoatOpen && session.openContainerId() > 0,
          "OPEN_INVENTORY on ChestBoat sends open_screen");
  const int boatCid = session.openContainerId();
  session.setGameMode(1);
  cw = {};
  cw.i16(37);
  cw.varInt(5);
  cw.varInt(data.registry.itemId("minecraft:oak_planks"));
  cw.varInt(0);
  cw.varInt(0);
  session.receive(framePacket(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cw.data));
  session.setGameMode(0);
  sendClick(session, data, boatCid, 27 + 27 + 1, 0, 0); // hotbar 1
  sendClick(session, data, boatCid, 0, 0, 0);           // boat chest slot 0
  sendCloseContainer(session, data, boatCid);
  require(boat->getContainerItem(0).is(Items::OAK_PLANKS) &&
              boat->getContainerItem(0).count == 5,
          "ChestBoat container slot persisted");
  sp->stopRiding();

  // Container minecarts are clicked directly, never mounted.
  auto cart = std::make_shared<MinecartChest>(world, sp->position + Vec3{2, 0, 0});
  world.addEntity(cart);
  (void)drainPackets(session);
  sendInteractEntity(session, data, cart->id);
  bool sawCartOpen = false;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == openScreenId)
      sawCartOpen = true;
  }
  require(sawCartOpen && session.openContainerId() > 0,
          "right click on MinecartChest sends open_screen");
  const int cartCid = session.openContainerId();
  session.setGameMode(1);
  cw = {};
  cw.i16(38);
  cw.varInt(2);
  cw.varInt(data.registry.itemId("minecraft:diamond"));
  cw.varInt(0);
  cw.varInt(0);
  session.receive(framePacket(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cw.data));
  session.setGameMode(0);
  sendClick(session, data, cartCid, 27 + 27 + 2, 0, 0); // hotbar 2
  sendClick(session, data, cartCid, 0, 0, 0);           // cart chest slot 0
  sendCloseContainer(session, data, cartCid);
  require(cart->getContainerItem(0).is(Items::DIAMOND) &&
              cart->getContainerItem(0).count == 2,
          "MinecartChest container slot persisted");
  require(!sp->getVehicle(), "cart never mounted");
}

void testDirectVehicleUse(const ProtocolData &data) {
  World world;
  prepareFlatStoneWorld(world, 0, 63);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.viewDistance = 2;
  opts.playerId = 103;
  opts.spawnPlayerEntity = true;
  Session s(world, data, opts);
  joinPlayer(s, data, "UseCart");
  s.setGameMode(0);
  auto player = s.playerEntity();
  const Vec3 pos{6.5, 64.0, 4.5};
  auto hopper = std::make_shared<MinecartHopper>(world, pos);
  hopper->setContainerItem(4, itemStack("minecraft:diamond", 3));
  auto chest = std::make_shared<MinecartChest>(world, pos);
  auto boat = std::make_shared<ChestBoat>(world, pos);
  auto raft = std::make_shared<ChestRaft>(world, pos);
  auto mule = std::make_shared<Mule>();
  mule->setPos(pos);
  mule->setTamed(true);
  mule->setChest(true);
  for (const auto &e : std::vector<std::shared_ptr<Entity>>{
           hopper, chest, boat, raft, mule})
    world.addEntity(e);
  auto open = [&](Entity &e, bool shift, int type, int slots, int hand = 0) {
    (void)drainPackets(s);
    sendInteractEntity(s, data, e.id, hand, shift);
    int cid = s.openContainerId();
    require(cid > 0 && !player->getVehicle(), "direct menu, no forced ride");
    bool opened = false, contents = false;
    for (const auto &pkt : drainPackets(s)) {
      Reader r(pkt.payload);
      if (pkt.id == data.packet("play", "clientbound",
                                slots == 17 ? "mount_screen_open" : "open_screen")) {
        opened = r.varInt() == cid && r.varInt() == type;
      } else if (pkt.id == data.packet("play", "clientbound", "container_set_content") &&
                 r.varInt() == cid) {
        (void)r.varInt();
        contents = r.varInt() == slots + 36;
      }
    }
    require(opened && contents, "vanilla menu type and slot count");
    return cid;
  };
  for (bool shift : {false, true}) {
    sendCloseContainer(s, data, open(*chest, shift, 2, 27));
    sendCloseContainer(s, data, open(*hopper, shift, 16, 5));
  }
  sendCloseContainer(s, data, open(*boat, true, 2, 27));
  sendCloseContainer(s, data, open(*raft, true, 2, 27));
  sendCloseContainer(s, data, open(*mule, true, 5, 17));
  int cid = open(*hopper, false, 16, 5, 1);
  sendClick(s, data, cid, 4, 0, 0);
  sendClick(s, data, cid, 2, 0, 0);
  sendCloseContainer(s, data, cid);
  require(hopper->getContainerItem(4).empty() &&
          hopper->getContainerItem(2).count == 3, "hopper cargo writes persist");
  cid = open(*hopper, false, 16, 5);
  hopper->setContainerItem(0, itemStack("minecraft:stone", 4));
  s.tick();
  bool refreshed = false;
  for (const auto &pkt : drainPackets(s)) {
    if (pkt.id != data.packet("play", "clientbound", "container_set_content"))
      continue;
    Reader r(pkt.payload);
    if (r.varInt() == cid && r.varInt() > 1 && r.varInt() == 41 &&
        r.varInt() == 4)
      refreshed = true;
  }
  require(refreshed, "external hopper transfer refreshes the menu");
  hopper->setPos({14.5,64,4.5});
  s.tick();
  require(!s.openContainerId(), "cart moving out of range closes the menu");
  sendInteractEntity(s, data, hopper->id);
  require(!s.openContainerId(), "remote cart cannot be opened");
  auto furnace = std::make_shared<MinecartFurnace>(world, pos);
  world.addEntity(furnace);
  s.setGameMode(1);
  Writer cw;
  cw.i16(36);
  cw.varInt(2);
  cw.varInt(data.registry.itemId("minecraft:coal"));
  cw.varInt(0);
  cw.varInt(0);
  s.receive(framePacket(data.packet("play","serverbound","set_creative_mode_slot"), cw.data));
  sendInteractEntity(s, data, furnace->id);
  require(furnace->fuel == 3600 && s.inventory()[0].count == 2, "creative fuel");
  s.setGameMode(0);
  sendInteractEntity(s, data, furnace->id);
  require(furnace->fuel == 7200 && s.inventory()[0].count == 1, "survival fuel");
  furnace->fuel = 30000;
  sendInteractEntity(s, data, furnace->id);
  require(furnace->fuel == 30000 && s.inventory()[0].count == 1, "fuel limit");
}

void testOpCommandBroadcast(const ProtocolData &data) {
  World world;
  prepareFlatStoneWorld(world, 1, 63);
  world.rules.sendCommandFeedback = true;

  command::Dispatcher dispatcher;
  command::registerVanillaCommands(dispatcher);
  command::Context ctx;
  ctx.world = &world;

  ServerOptions opOpts;
  opOpts.spawn = {4.5, 64.0, 4.5};
  opOpts.chunks = {{0, 0}};
  opOpts.viewDistance = 2;
  opOpts.playerId = 201;
  opOpts.spawnPlayerEntity = true;
  opOpts.commandPermissionLevel = 2;

  ServerOptions op2Opts = opOpts;
  op2Opts.playerId = 202;

  ServerOptions nonOpOpts = opOpts;
  nonOpOpts.playerId = 203;
  nonOpOpts.commandPermissionLevel = 0;

  Session opSender(world, data, opOpts);
  Session opListener(world, data, op2Opts);
  Session nonOpListener(world, data, nonOpOpts);
  opSender.attachCommands(&dispatcher, &ctx);
  opListener.attachCommands(&dispatcher, &ctx);
  nonOpListener.attachCommands(&dispatcher, &ctx);

  int observerCalls = 0;
  opSender.onCommandBroadcast = [&](std::string_view sender,
                                    const command::Message &msg) {
    if (sender == "OpOne" && msg.broadcast)
      ++observerCalls;
  };

  joinPlayer(opSender, data, "OpOne");
  joinPlayer(opListener, data, "OpTwo");
  joinPlayer(nonOpListener, data, "NonOp");
  (void)drainPackets(opSender);
  (void)drainPackets(opListener);
  (void)drainPackets(nonOpListener);

  Writer cmd;
  cmd.string("worldborder center 10 20");
  opSender.receive(framePacket(
      data.packet("play", "serverbound", "chat_command"), cmd.data));

  const int sysChatId = data.packet("play", "clientbound", "system_chat");
  auto hasAdminBroadcast = [&](Session &s) {
    bool found = false;
    for (const auto &pkt : drainPackets(s)) {
      if (pkt.id != sysChatId)
        continue;
      std::size_t consumed = 0;
      const nbt::Tag tag = nbt::readNetworkAny(pkt.payload, &consumed);
      if (const nbt::Tag *tr = tag.get("translate");
          tr && tr->isString() && tr->asStringView() == "chat.type.admin") {
        found = true;
      }
    }
    return found;
  };

  require(observerCalls == 1, "onCommandBroadcast observer fired");
  require(hasAdminBroadcast(opListener),
          "other OP session receives broadcast=true chat.type.admin");
  require(!hasAdminBroadcast(nonOpListener),
          "non-OP session must NOT receive OP broadcast");

  // Disable sendCommandFeedback -> broadcast suppressed.
  world.rules.sendCommandFeedback = false;
  (void)drainPackets(opSender);
  Writer cmd2;
  cmd2.string("worldborder center 30 40");
  opSender.receive(framePacket(
      data.packet("play", "serverbound", "chat_command"), cmd2.data));
  require(!hasAdminBroadcast(opListener),
          "sendCommandFeedback=false suppresses OP broadcast");
  require(observerCalls == 1,
          "sendCommandFeedback=false suppresses observer callback");
}

// ---------------------------------------------------------------------------
// 2. World Time / SkyDarken / Moon / Slime & POI + CustomSpawners
// ---------------------------------------------------------------------------

void testWorldTimeSkyDarkenMoonAndPoiSpawners(
    const worldgen::WorldgenRegistries &regs) {
  // 1. skyDarken & moonBrightness & surfaceSlimeSpawnChance + override preservation
  {
    World world(-64, 320);
    world.setDayTime(6000); // noon
    world.tick();
    require(world.skyDarken == 0,
            "clear noon must auto-compute skyDarken == 0");

    world.setDayTime(18000); // midnight
    world.tick();
    require(world.skyDarken == 11,
            "clear midnight must auto-compute skyDarken == 11");

    world.setDayTime(6000);
    world.weather().rainLevel = 1.0f;
    world.weather().thunderLevel = 1.0f;
    world.tick();
    require(world.skyDarken > 0,
            "rain+thunder at noon increases skyDarken");

    world.weather().rainLevel = 0.0f;
    world.weather().thunderLevel = 0.0f;
    constexpr std::array<float, 8> kExpectedMoon{
        1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};
    for (int phase = 0; phase < 8; ++phase) {
      world.setDayTime(static_cast<std::int64_t>(phase) * 24000LL);
      world.tick();
      require(std::abs(world.moonBrightness() - kExpectedMoon[phase]) < 1e-5f,
              "moonBrightness must match 26.1 phase curve");
      require(std::abs(world.surfaceSlimeSpawnChance -
                       kExpectedMoon[phase] * 0.5f) < 1e-5f,
              "surfaceSlimeSpawnChance must follow moonBrightness * 0.5f");
    }

    // Explicit test overrides must persist across ticks until cleared.
    world.setSkyDarken(7);
    world.setDayTime(6000);
    world.tick();
    require(world.skyDarken == 7, "setSkyDarken override survives tick");

    world.clearSkyDarkenOverride();
    world.skyDarken = 9; // direct field write override
    world.tick();
    require(world.skyDarken == 9, "direct skyDarken=9 write survives tick");

    world.setSurfaceSlimeSpawnChance(0.123f);
    world.setDayTime(4 * 24000); // moon phase 4 -> auto 0.0
    world.tick();
    require(std::abs(world.surfaceSlimeSpawnChance - 0.123f) < 1e-5f,
            "setSurfaceSlimeSpawnChance override survives tick");

    world.clearSurfaceSlimeSpawnChanceOverride();
    world.surfaceSlimeSpawnChance = 0.37f;
    world.tick();
    require(std::abs(world.surfaceSlimeSpawnChance - 0.37f) < 1e-5f,
            "direct surfaceSlimeSpawnChance write survives tick");
  }

  // 2. PoiStorage::sectionsToVillage 0..6 BFS DistanceTracker
  {
    PoiStorage pois(-64, 320);
    const PoiPos center{8, 70, 8}; // section (0, 4, 0)
    require(pois.add(center, PoiTypeId::Meeting), "add meeting POI");
    require(pois.sectionsToVillage(0, 4, 0) == 7,
            "unoccupied village POI must NOT count as village center");
    require(pois.acquireTicket(center), "occupy meeting POI");
    require(pois.sectionsToVillage(0, 4, 0) == 0 &&
                pois.isVillageCenter(0, 4, 0),
            "occupied village POI section has distance 0");
    require(pois.sectionsToVillage(1, 5, -1) == 1,
            "26-neighbor section has Chebyshev distance 1");
    require(pois.sectionsToVillage(5, 4, -3) == 5,
            "section at Chebyshev distance 5");
    require(pois.sectionsToVillage(6, 10, 0) == 6,
            "section at Chebyshev distance 6");
    require(pois.sectionsToVillage(7, 4, 0) == 7,
            "section beyond distance 6 returns 7");
    require(pois.releaseTicket(center), "release meeting POI");
    require(pois.sectionsToVillage(0, 4, 0) == 7,
            "releasing ticket invalidates village DistanceTracker");
  }

  // 3. CatSpawner uses sectionsToVillage, WanderingTraderSpawner sets home/wanderTarget,
  //    PatrolSpawner sets patrolLeader + patrolTarget + Ominous Banner.
  {
    World world(-64, 320);
    world.spawnRegistries = &regs;
    world.rules.spawnMobs = true;
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.setDayTime(6000);
    prepareFlatStoneWorld(world, 4, 63);
    for (int cx = -4; cx <= 4; ++cx) {
      for (int cz = -4; cz <= 4; ++cz) {
        for (int sy = world.minY() >> 4; sy <= (world.maxY() - 1) >> 4; ++sy) {
          world.setSectionBiomes(cx, sy, cz,
                                 makeUniformSectionBiomes("minecraft:plains"));
        }
      }
    }
    auto player = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 8.5}, "P");
    world.addEntity(player);

    // Put 6 occupied HOME POIs in section (0, 4, 0) -> >4 occupied homes + sectionsToVillage <= 2.
    for (int i = 0; i < 6; ++i)
      world.pois().addWithTickets(PoiPos{4 + i * 2, 64, 8}, PoiTypeId::Home, 0);

    bool catSpawned = false;
    for (int i = 0; i < 64 && !catSpawned; ++i) {
      world.customSpawners().cat.setNextTickForTesting(1);
      world.tickCustomSpawners(false);
      for (const auto &e : world.entities) {
        if (e && e->typeName() == "minecraft:cat") {
          catSpawned = true;
          break;
        }
      }
    }
    require(catSpawned, "CatSpawner spawns village cat via sectionsToVillage");
  }

  {
    World world(-64, 320);
    world.spawnRegistries = &regs;
    world.rules.spawnMobs = true;
    world.rules.spawnWanderingTraders = true;
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);
    world.setDayTime(6000);
    prepareFlatStoneWorld(world, 4, 63);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 8.5}, "P");
    world.addEntity(player);
    const PoiPos meetPos{12, 64, 12};
    world.pois().addWithTickets(meetPos, PoiTypeId::Meeting, 31);

    WanderingTrader *wt = nullptr;
    for (int i = 0; i < 200 && !wt; ++i) {
      world.customSpawners().wanderingTrader.setTickDelayForTesting(1);
      world.customSpawners().wanderingTrader.setSpawnDelayForTesting(1);
      world.customSpawners().wanderingTrader.setSpawnChanceForTesting(75);
      world.tickCustomSpawners(true);
      for (const auto &e : world.entities) {
        if (auto *t = dynamic_cast<WanderingTrader *>(e.get())) {
          wt = t;
          break;
        }
      }
    }
    require(wt != nullptr, "WanderingTraderSpawner spawned WanderingTrader");
    require(wt->hasHome() && wt->homeRadius() == 16,
            "WanderingTrader has home radius 16 set");
    require(wt->wanderTarget().has_value(),
            "WanderingTrader has wanderTarget set");
  }

  {
    World world(-64, 320);
    world.spawnRegistries = &regs;
    world.setDifficulty(Difficulty::Normal);
    world.rules.spawnMobs = true;
    world.rules.spawnPatrols = true;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);
    world.setDayTime(5 * 24000LL + 6000); // day >= 5 so PatrolSpawner active
    world.tick();
    prepareFlatStoneWorld(world, 4, 63);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 8.5}, "P");
    world.addEntity(player);

    PatrollingMonster *leader = nullptr;
    for (int i = 0; i < 300 && !leader; ++i) {
      world.customSpawners().patrol.setNextTickForTesting(1);
      world.tickCustomSpawners(true);
      for (const auto &e : world.entities) {
        if (auto *pm = dynamic_cast<PatrollingMonster *>(e.get());
            pm && pm->isPatrolLeader()) {
          leader = pm;
          break;
        }
      }
    }
    require(leader != nullptr, "PatrolSpawner spawned patrol leader");
    require(leader->patrolTarget().has_value(),
            "PatrolSpawner set patrolTarget on patrol leader");
    require(leader->getItemBySlot(EquipmentSlot::Head).is(Items::WHITE_BANNER),
            "PatrolSpawner leader wears Ominous Banner in Head slot");
  }
}

// ---------------------------------------------------------------------------
// 3. WorldGen Entities & Simple Dungeon Chest Loot
// ---------------------------------------------------------------------------

void testWorldGenEntitiesAndDungeonLoot(
    const worldgen::WorldgenRegistries &regs) {
  const auto *templates = regs.templateCache();
  require(templates != nullptr, "template cache loaded");

  auto runPieceEntities = [&](worldgen::ProceduralPieceType ptype,
                              std::string_view templateId, Rotation rot) {
    const auto *tmpl = templates->getOrLoad(templateId);
    require(tmpl != nullptr, "loaded structure template " + std::string(templateId));

    worldgen::StructurePiece piece;
    piece.kind = worldgen::StructurePiece::Kind::ProceduralPiece;
    piece.proceduralType = ptype;
    piece.templateId = std::string(templateId);
    piece.position = {0, 80, 0};
    piece.rotation = rot;
    piece.boundingBox =
        tmpl->boundingBox(piece.position, rot, {0, 0, 0}, Mirror::None);

    const int minCx = (piece.boundingBox.minX >> 4);
    const int maxCx = (piece.boundingBox.maxX >> 4);
    const int minCz = (piece.boundingBox.minZ >> 4);
    const int maxCz = (piece.boundingBox.maxZ >> 4);

    std::vector<std::shared_ptr<worldgen::ProtoChunk>> protos;
    for (int cz = minCz - 1; cz <= maxCz + 1; ++cz) {
      for (int cx = minCx - 1; cx <= maxCx + 1; ++cx) {
        auto p = std::make_shared<worldgen::ProtoChunk>(ChunkTicketPos{cx, cz},
                                                        -64, 384);
        p->setPersistedStatus(worldgen::ChunkStatusId::Features);
        protos.push_back(std::move(p));
      }
    }
    auto protoAt = [&](int cx, int cz) -> std::shared_ptr<worldgen::ProtoChunk> {
      for (const auto &p : protos)
        if (p->pos().x == cx && p->pos().z == cz)
          return p;
      return nullptr;
    };

    const auto &step = worldgen::ChunkPyramid::generationPyramid().getStepTo(
        worldgen::ChunkStatusId::Features);
    worldgen::LegacyRandomSource rng(42);
    std::vector<nbt::Tag> allEntities;
    for (int cz = minCz; cz <= maxCz; ++cz) {
      for (int cx = minCx; cx <= maxCx; ++cx) {
        std::vector<BaseChunk *> cache(9, nullptr);
        std::vector<std::shared_ptr<BaseChunk>> pinned;
        auto center = protoAt(cx, cz);
        for (int dz = -1; dz <= 1; ++dz) {
          for (int dx = -1; dx <= 1; ++dx) {
            auto p = protoAt(cx + dx, cz + dz);
            cache[static_cast<std::size_t>(dz + 1) * 3 +
                  static_cast<std::size_t>(dx + 1)] = p.get();
            pinned.push_back(p);
          }
        }
        worldgen::WorldGenRegion region(step, *center, std::move(cache), 1, 42,
                                        std::move(pinned));
        const worldgen::BoundingBox cb{cx << 4, -64, cz << 4, (cx << 4) + 15,
                                       320, (cz << 4) + 15};
        worldgen::placeStructurePieceBlocks(piece, *templates, regs, region, cb,
                                            rng);
        for (const auto &etag : center->entities())
          allEntities.push_back(etag);
      }
    }
    return allEntities;
  };

  // End City ship: Shulker + ItemFrame holding Elytra facing rotated South (West for CW90).
  {
    const auto ents = runPieceEntities(worldgen::ProceduralPieceType::EndCity,
                                       "minecraft:end_city/ship",
                                       Rotation::Clockwise90);
    int shulkers = 0;
    int elytraFrames = 0;
    for (const nbt::Tag &e : ents) {
      const auto *idTag = e.get("id");
      if (!idTag || !idTag->isString())
        continue;
      if (idTag->asStringView() == "minecraft:shulker") {
        ++shulkers;
      } else if (idTag->asStringView() == "minecraft:item_frame") {
        const auto *itemTag = e.get("Item");
        const auto *facingTag = e.get("facing");
        const auto *legacyFacing = e.get("Facing");
        const auto *itemIdTag = itemTag ? itemTag->get("id") : nullptr;
        const int expectedFacing = static_cast<int>(
            rotateDirection(Direction::South, Rotation::Clockwise90));
        int gotFacing = -1;
        if (facingTag && facingTag->isInteger())
          gotFacing = static_cast<int>(facingTag->asNumber());
        else if (legacyFacing && legacyFacing->isInteger())
          gotFacing = static_cast<int>(legacyFacing->asNumber());
        if (itemIdTag && itemIdTag->isString() &&
            itemIdTag->asStringView() == "minecraft:elytra" &&
            gotFacing == expectedFacing) {
          ++elytraFrames;
        }
      }
    }
    require(shulkers >= 1, "end_city/ship spawned shulker entities");
    require(elytraFrames == 1,
            "end_city/ship spawned item_frame holding elytra facing rotated South");
  }

  // Woodland Mansion: Mage->evoker, Warrior->vindicator, Group of Allays->1..3 allays.
  {
    const auto ents1 =
        runPieceEntities(worldgen::ProceduralPieceType::WoodlandMansion,
                         "minecraft:woodland_mansion/1x2_d3", Rotation::None);
    bool hasEvoker = false, hasVindicator = false;
    for (const nbt::Tag &e : ents1) {
      if (const auto *id = e.get("id"); id && id->isString()) {
        if (id->asStringView() == "minecraft:evoker")
          hasEvoker = true;
        if (id->asStringView() == "minecraft:vindicator")
          hasVindicator = true;
      }
    }
    require(hasEvoker && hasVindicator,
            "woodland_mansion/1x2_d3 spawned evoker and vindicator");

    const auto ents2 =
        runPieceEntities(worldgen::ProceduralPieceType::WoodlandMansion,
                         "minecraft:woodland_mansion/2x2_a1", Rotation::None);
    int allays = 0;
    for (const nbt::Tag &e : ents2) {
      if (const auto *id = e.get("id");
          id && id->isString() && id->asStringView() == "minecraft:allay") {
        ++allays;
      }
    }
    require(allays >= 4 && allays <= 12,
            "woodland_mansion/2x2_a1 spawned allays (" +
                std::to_string(allays) + ")");
  }

  // MonsterRoom feature writes minecraft:chests/simple_dungeon LootTable onto ChestBlockEntity.
  {
    const auto *monsterRoom = regs.findConfiguredFeature("minecraft:monster_room");
    const auto *ns = regs.findNoiseSettings("minecraft:overworld");
    require(monsterRoom != nullptr && ns != nullptr,
            "monster_room feature & overworld settings present");
    worldgen::NoiseBasedChunkGenerator gen(
        regs, *ns,
        std::make_shared<worldgen::FixedBiomeSource>("minecraft:plains"),
        -64, 384);

    bool verifiedChestLoot = false;
    for (int seedTrial = 1; seedTrial <= 32 && !verifiedChestLoot; ++seedTrial) {
      std::vector<std::shared_ptr<worldgen::ProtoChunk>> protos;
      for (int cz = -1; cz <= 1; ++cz) {
        for (int cx = -1; cx <= 1; ++cx) {
          auto p = std::make_shared<worldgen::ProtoChunk>(
              ChunkTicketPos{cx, cz}, -64, 384);
          p->setPersistedStatus(worldgen::ChunkStatusId::Features);
          for (int lx = 0; lx < 16; ++lx) {
            for (int lz = 0; lz < 16; ++lz) {
              for (int y = 8; y <= 16; ++y) {
                p->setBlockState((cx << 4) + lx, y, (cz << 4) + lz,
                                 Blocks::STONE.defaultState());
              }
            }
          }
          // Carve a 1-wide doorway at x=8 on z=4..5 and z=11..12 so holeCount == 2 (in [1..5]).
          if (cx == 0 && cz == 0) {
            for (int y = 10; y <= 11; ++y) {
              p->setBlockState(8, y, 4, Blocks::AIR.defaultState());
              p->setBlockState(8, y, 5, Blocks::AIR.defaultState());
              p->setBlockState(8, y, 11, Blocks::AIR.defaultState());
              p->setBlockState(8, y, 12, Blocks::AIR.defaultState());
            }
          }
          protos.push_back(std::move(p));
        }
      }
      const auto &step = worldgen::ChunkPyramid::generationPyramid().getStepTo(
          worldgen::ChunkStatusId::Features);
      std::vector<BaseChunk *> cache(9, nullptr);
      std::vector<std::shared_ptr<BaseChunk>> pinned;
      for (std::size_t i = 0; i < 9; ++i) {
        cache[i] = protos[i].get();
        pinned.push_back(protos[i]);
      }
      worldgen::WorldGenRegion region(step, *protos[4], std::move(cache), 1,
                                      seedTrial, std::move(pinned));
      worldgen::LegacyRandomSource rng(static_cast<std::int64_t>(seedTrial));
      if (!monsterRoom->place(region, gen, seedTrial, rng, Pos{8, 10, 8}))
        continue;
      for (const auto &p : protos) {
        for (const nbt::Tag &be : p->pendingBlockEntities()) {
          const auto *id = be.get("id");
          const auto *lt = be.get("LootTable");
          const auto *ls = be.get("LootTableSeed");
          if (id && id->isString() &&
              id->asStringView() == "minecraft:chest" && lt && lt->isString() &&
              lt->asStringView() == "minecraft:chests/simple_dungeon" &&
              ls && ls->isInteger()) {
            verifiedChestLoot = true;
            break;
          }
        }
      }
    }
    require(verifiedChestLoot,
            "monster_room writes minecraft:chests/simple_dungeon LootTable & LootTableSeed");
  }
}

// ---------------------------------------------------------------------------
// 4. Commands: /locate structure #tag JSON, /place feature without gen, /place jigsaw
// ---------------------------------------------------------------------------

struct ScopedCwd {
  std::filesystem::path oldCwd;
  explicit ScopedCwd(const std::filesystem::path &target)
      : oldCwd(std::filesystem::current_path()) {
    std::filesystem::current_path(target);
  }
  ~ScopedCwd() {
    std::error_code ec;
    std::filesystem::current_path(oldCwd, ec);
  }
};

void testLocateAndPlaceCommands(const worldgen::WorldgenRegistries &regs,
                                const std::filesystem::path &scratchRoot) {
  command::Dispatcher dispatcher;
  command::registerVanillaCommands(dispatcher);

  // 1. /locate structure #tag loading tags/worldgen/structure/*.json (with recursion + fallback)
  {
    std::error_code ec;
    std::filesystem::remove_all(scratchRoot, ec);
    const std::filesystem::path tagFile =
        scratchRoot / "assets" / "worldgen26_1" / "data" / "minecraft" / "tags" /
        "worldgen" / "structure" / "wave_d_custom.json";
    std::filesystem::create_directories(tagFile.parent_path(), ec);
    {
      std::ofstream out(tagFile, std::ios::binary);
      out << "{\"values\":[\"minecraft:swamp_hut\",\"#minecraft:on_ocean_explorer_maps\"]}";
    }

    World world(-64, 320);
    world.spawnRegistries = &regs;
    world.loadChunk(5, 0);
    WorldChunk *wc = world.chunkMap().findWorldChunk(5, 0);
    require(wc != nullptr, "chunk (5, 0) loaded");
    worldgen::StructureStart monumentStart;
    monumentStart.structureId = "minecraft:monument";
    monumentStart.chunkPos = {5, 0};
    worldgen::StructurePiece dummyPiece;
    dummyPiece.boundingBox = {80, 40, 0, 90, 60, 10};
    monumentStart.pieces.push_back(dummyPiece);
    require(worldgen::setStructureStart(*wc, std::move(monumentStart)),
            "attached monument structure start");

    command::Context ctx;
    ctx.world = &world;
    command::Source src;
    src.permissionLevel = 2;
    src.name = "CmdTester";
    src.world = &world;
    src.position = {0.0, 64.0, 0.0};

    {
      ScopedCwd cwdGuard(scratchRoot);
      src.messages.clear();
      const int dist = dispatcher.run("locate structure #minecraft:wave_d_custom",
                                      src, ctx);
      require(dist > 0 && !src.messages.empty() &&
                  src.messages.back().key == "commands.locate.structure.success",
              "/locate structure #tag resolved JSON tag with nested #tag");
    }
    std::filesystem::remove_all(scratchRoot, ec);
  }

  // 2. /place feature non-tree without ChunkGenerator attached to World
  {
    World world(-64, 320);
    world.spawnRegistries = &regs;
    world.chunkGenerator = nullptr;
    prepareFlatStoneWorld(world, 2, 63);
    for (int x = -5; x <= 5; ++x)
      for (int z = -5; z <= 5; ++z)
        for (int y = -22; y <= -10; ++y)
          world.setBlock({x, y, z}, Blocks::DEEPSLATE.defaultState(), 2);

    command::Context ctx;
    ctx.world = &world;
    command::Source src;
    src.permissionLevel = 2;
    src.name = "FeatureTester";
    src.world = &world;
    src.position = {0.0, 64.0, 0.0};

    const int res = dispatcher.run(
        "place feature minecraft:ore_diamond_large 0 -16 0", src, ctx);
    require(res == 1 && !src.messages.empty() &&
                src.messages.back().key == "commands.place.feature.success",
            "/place feature non-tree succeeds without ChunkGenerator");
    bool foundOre = false;
    for (int x = -6; x <= 6 && !foundOre; ++x)
      for (int z = -6; z <= 6 && !foundOre; ++z)
        for (int y = -24; y <= -8 && !foundOre; ++y)
          if (world.getBlock({x, y, z}).is(Blocks::DEEPSLATE_DIAMOND_ORE))
            foundOre = true;
    require(foundOre,
            "/place feature without generator placed deepslate_diamond_ore");
  }

  // 3. /place jigsaw multi-piece pool placement with keepJigsaws=false
  {
    World world(-64, 320);
    world.spawnRegistries = &regs;
    world.chunkGenerator = nullptr;
    world.setSeed(777);
    for (int cx = -4; cx <= 4; ++cx)
      for (int cz = -4; cz <= 4; ++cz)
        world.loadChunk(cx, cz);

    command::Context ctx;
    ctx.world = &world;
    command::Source src;
    src.permissionLevel = 2;
    src.name = "JigsawTester";
    src.world = &world;
    src.position = {0.0, 70.0, 0.0};

    require(dispatcher.run(
                "place jigsaw minecraft:village/plains/town_centers "
                "minecraft:missing_anchor_name 2 0 70 0",
                src, ctx) == 0 &&
                !src.messages.empty() &&
                src.messages.back().key == "commands.place.jigsaw.failed",
            "/place jigsaw rejects missing target anchor");

    src.messages.clear();
    const int ok = dispatcher.run(
        "place jigsaw minecraft:village/plains/town_centers minecraft:street 2 0 70 0",
        src, ctx);
    require(ok == 1 && !src.messages.empty() &&
                src.messages.back().key == "commands.place.jigsaw.success",
            "/place jigsaw town_centers succeeded");

    int placedBlocks = 0;
    int jigsawBlocksRemaining = 0;
    int chunksWithBlocks = 0;
    for (int cx = -4; cx <= 4; ++cx) {
      for (int cz = -4; cz <= 4; ++cz) {
        int chunkBlocks = 0;
        for (int lx = 0; lx < 16; ++lx) {
          for (int lz = 0; lz < 16; ++lz) {
            for (int y = 50; y <= 105; ++y) {
              const BlockState s =
                  world.getBlock({cx * 16 + lx, y, cz * 16 + lz});
              if (!s.isAir()) {
                ++placedBlocks;
                ++chunkBlocks;
              }
              if (s.is(Blocks::JIGSAW))
                ++jigsawBlocksRemaining;
            }
          }
        }
        if (chunkBlocks > 0)
          ++chunksWithBlocks;
      }
    }
    require(placedBlocks > 20 && chunksWithBlocks >= 2,
            "/place jigsaw expanded multi-piece village across multiple chunks");
    require(jigsawBlocksRemaining == 0,
            "/place jigsaw converted all minecraft:jigsaw blocks (keepJigsaws=false)");
  }
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 4) {
    std::cerr << "usage: todo_net_world_spawn_tests <assets/protocol775> "
                 "<assets/worldgen26_1> <scratch_dir>\n";
    return 2;
  }
  const std::filesystem::path protocolDir(argv[1]);
  const std::filesystem::path worldgenDir(argv[2]);
  const std::filesystem::path scratchRoot(argv[3]);

  const ProtocolData data(protocolDir);
  const worldgen::WorldgenRegistries regs =
      worldgen::WorldgenRegistries::loadFromDirectory(worldgenDir);
  testBlockInteractionRange(data);
  testWanderingTraderRightClickTrading(data);
  testMountJumpAndOpenInventory(data);
    testDirectVehicleUse(data);
  testOpCommandBroadcast(data);
  testWorldTimeSkyDarkenMoonAndPoiSpawners(regs);
  testWorldGenEntitiesAndDungeonLoot(regs);
  testLocateAndPlaceCommands(regs, scratchRoot);

  std::cout << "todo_net_world_spawn_tests: ALL PASSED\n";
  return 0;
}
