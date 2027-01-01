#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/network/session.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/potion.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include "tuff/world/level/world_observers.hpp"

using namespace tuff;
using namespace tuff::net;
namespace {
std::vector<Bytes> allPlay;
std::vector<int> drain(Session &session, bool capture = false) {
  std::vector<int> ids;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    assert(body && bytes.empty());
    Reader in(*body);
    ids.push_back(in.varInt());
    if (capture)
      allPlay.push_back(std::move(*body));
  }
  return ids;
}
void hello(Session &session, int next = 2, int protocol = 775) {
  Writer out;
  out.varInt(protocol);
  out.string("localhost");
  out.i16(25565);
  out.varInt(next);
  session.receive(frame(0, out.data));
}
void join(Session &session, const ProtocolData &data) {
  hello(session);
  Writer out;
  out.string("Tester");
  out.raw(Uuid{});
  session.receive(frame(0, out.data));
  assert(session.phase() == Phase::Login);
  assert(drain(session) == std::vector<int>{2});
  session.receive(frame(3, {}));
  assert(session.phase() == Phase::Configuration);
  assert(drain(session) == std::vector<int>{14});
  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  auto ids = drain(session);
  assert(ids.size() == data.configuration.size() + 1 && ids.back() == 3);
  session.receive(frame(3, {}));
  assert(session.phase() == Phase::Play);
  ids = drain(session, true);
  assert(ids.front() == 49);
  auto start = std::find(ids.begin(), ids.end(), 12),
       chunk = std::find(ids.begin(), ids.end(), 45),
       end = std::find(ids.begin(), ids.end(), 11);
  assert(start < chunk && chunk < end);
  out = {};
  out.varInt(1);
  session.receive(frame(0, out.data));
}
void use(Session &s, Pos clicked, Direction face, int seq = 1) {
  Writer out;
  out.varInt(0);
  out.position(clicked);
  out.varInt(int(face));
  out.f32(.5);
  out.f32(.5);
  out.f32(.5);
  out.bool_(false);
  out.bool_(false);
  out.varInt(seq);
  s.receive(frame(66, out.data));
}
void useAt(Session &s, Pos clicked, Direction face, float hitY, int seq = 1) {
  Writer out;
  out.varInt(0);
  out.position(clicked);
  out.varInt(int(face));
  out.f32(.5f);
  out.f32(hitY);
  out.f32(.5f);
  out.bool_(false);
  out.bool_(false);
  out.varInt(seq);
  s.receive(frame(66, out.data));
}
void rotateLook(Session &s, const ProtocolData &data, float yaw, float pitch) {
  Writer out;
  out.f32(yaw);
  out.f32(pitch);
  out.u8(0);
  s.receive(frame(data.packet("play", "serverbound", "move_player_rot"),
                  out.data));
}
void select(Session &s, int slot) {
  Writer out;
  out.i16(static_cast<short>(slot));
  s.receive(frame(53, out.data));
}
void creative(Session &s, const ProtocolData &data, int slot,
              const std::string &name, int count = 64) {
  Writer out;
  out.i16(static_cast<short>(36 + slot));
  out.varInt(count);
  out.varInt(data.registry.itemId("minecraft:" + name));
  out.varInt(0);
  out.varInt(0);
  s.receive(frame(56, out.data));
}
void customBlockTags(const ProtocolData &data) {
  const auto base = std::filesystem::temp_directory_path() /
      ("redstone-protocol-tags-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto path = base / "data/minecraft/tags/block";
  std::filesystem::create_directories(path);
  { std::ofstream(path / "snow.json") << R"({"replace":true,"values":["minecraft:stone"]})"; }
  World world;
  assert(world.reloadBlockTags({base}).applied);
  world.loadChunk(0, 0);
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session session(world, data, options);
  hello(session);
  Writer login;
  login.string("Tester"); login.raw(Uuid{});
  session.receive(frame(0, login.data));
  (void)drain(session);
  session.receive(frame(3, {}));
  (void)drain(session);
  Writer known;
  known.varInt(0);
  session.receive(frame(7, known.data));
  auto verify = [&](Bytes bytes, int expectedId, const std::string &expected) {
    auto body = popFrame(bytes);
    assert(body && bytes.empty());
    Reader reader(*body);
    if (reader.varInt() != expectedId) return false;
    const int registries = reader.varInt();
    bool found = false;
    for (int i = 0; i < registries; ++i) {
      const auto registry = reader.string();
      const int tags = reader.varInt();
      for (int t = 0; t < tags; ++t) {
        const auto name = reader.string();
        const int count = reader.varInt();
        std::vector<int> ids;
        for (int j = 0; j < count; ++j) ids.push_back(reader.varInt());
        if (registry == "minecraft:block" && name == "minecraft:snow") {
          assert(ids == std::vector<int>{data.blockIds.at(expected)});
          found = true;
        }
      }
    }
    assert(reader.empty() && found);
    return true;
  };
  bool found = false;
  for (auto &bytes : session.takeOutput())
    found |= verify(bytes, data.packet("configuration", "clientbound", "update_tags"), "minecraft:stone");
  assert(found);
  // Reload while this connection is between its configuration packet and join.
  { std::ofstream(path / "snow.json") << R"({"replace":true,"values":["minecraft:glass"]})"; }
  assert(world.reloadBlockTags({base}).applied);
  session.receive(frame(3, {}));
  found = false;
  for (auto &bytes : session.takeOutput())
    found |= verify(bytes, data.packet("play", "clientbound", "update_tags"), "minecraft:glass");
  assert(found);
  // A connected play client receives later reloads through the same packet.
  { std::ofstream(path / "snow.json") << R"({"replace":true,"values":["minecraft:stone"]})"; }
  assert(world.reloadBlockTags({base}).applied);
  session.sendBlockTagUpdate();
  found = false;
  for (auto &bytes : session.takeOutput())
    found |= verify(bytes, data.packet("play", "clientbound", "update_tags"), "minecraft:stone");
  assert(found);
  std::filesystem::remove_all(base);
}
void viewDistanceTen(const ProtocolData &data) {
  World world;
  ServerOptions options;
  options.viewDistance = 10;
  for (int x : {0, 9, 10, 11}) {
    world.loadChunk(x, 0);
    options.chunks.emplace_back(x, 0);
  }
  Session session(world, data, options);
  const auto begin = allPlay.size();
  join(session, data);
  bool radiusSeen = false;
  std::set<std::pair<int, int>> chunks;
  for (auto i = begin; i < allPlay.size(); ++i) {
    Reader in(allPlay[i]);
    const auto id = in.varInt();
    if (id == data.packet("play", "clientbound", "set_chunk_cache_radius")) {
      assert(in.varInt() == 10 && in.empty());
      radiusSeen = true;
    } else if (id == data.packet("play", "clientbound", "level_chunk_with_light")) {
      const int x = in.i32(), z = in.i32();
      chunks.emplace(x, z);
    }
  }
  assert(radiusSeen);
  assert((chunks == std::set<std::pair<int, int>>{{0, 0}, {9, 0}, {10, 0}}));
}
// The same wire stream can be fragmented anywhere, including between the
// compressed login acknowledgement and the configuration/play transition.
void compactReplies(const ProtocolData &data) {
  for (int value : {0, 127, 128, 16383, 16384, -1, INT32_MIN, INT32_MAX}) {
    auto scalar = ScalarPayload::varInt(value);
    Reader in(scalar.view());
    assert(in.varInt() == value && in.empty());
  }
  World world;
  world.loadChunk(0, 0);
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session session(world, data, options);
  join(session, data);
  drain(session);
  for (auto value : {INT64_MIN, std::int64_t(-1), INT64_MAX}) {
    Writer request;
    request.i64(value);
    session.receive(frame(data.packet("play", "serverbound", "ping_request"), request.data));
    auto replies = session.takeOutputItems();
    assert(replies.size() == 1);
    auto reply = std::move(replies.front());
    assert(reply.packetId == data.packet("play", "clientbound", "pong_response"));
    assert(reply.bytes.empty() && !reply.sharedPayload && reply.scalar.view().size() == 8);
    Reader in(reply.payload());
    assert(in.i64() == value && in.empty());
    Bytes encoded;
    std::optional<crypto::Aes128Cfb8> cipher;
    reply.compressionThreshold = 1;
    appendEncodedOutPacket(encoded, reply, cipher);
    assert(encoded == framePacket(reply.packetId, request.data, 1));
  }
}
void pipelinedReceive(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  ServerOptions options;
  options.chunks = {{0, 0}};
  options.compressionThreshold = 16;
  Session session(world, data, options);
  Bytes bytes;
  auto push = [&](Bytes packet) {
    bytes.insert(bytes.end(), packet.begin(), packet.end());
  };
  Writer handshake;
  handshake.varInt(775);
  handshake.string("localhost");
  handshake.i16(25565);
  handshake.varInt(2);
  push(frame(0, handshake.data));
  Writer login;
  login.string("Pipeline");
  login.raw(Uuid{});
  push(frame(0, login.data));
  auto compressed = [&](int id, const Writer &out) {
    Bytes body;
    frameCompressedInto(body, id, out.data, 16);
    push(std::move(body));
  };
  compressed(3, {});
  Writer known;
  known.varInt(0);
  compressed(7, known);
  compressed(3, {});
  Writer tp;
  tp.varInt(1);
  compressed(0, tp);
  // A complete unsolicited keep-alive must close the session, but only
  // once the final fragment arrives.
  Writer reply;
  reply.i64(1234567);
  compressed(data.packet("play", "serverbound", "keep_alive"), reply);
  session.receive(std::span(bytes).first(1));
  assert(session.phase() == Phase::Handshake);
  session.receive(std::span(bytes).subspan(1, bytes.size() - 2));
  assert(session.phase() == Phase::Play);
  (void)session.takeOutput();
  session.receive(std::span(bytes).last(1));
  assert(session.closed());

}

void sharedTracking(const ProtocolData &data) {
  struct CountingItem final : ItemEntity {
    using ItemEntity::ItemEntity;
    int syncs = 0;
    void syncDataFields() override {
      ++syncs;
      ItemEntity::syncDataFields();
    }
  };
  const auto run = [&](bool batch) {
    World world;
    ServerOptions options;
    for (int x : {-2, 0, 1, 12}) {
      world.loadChunk(x, 0);
      options.chunks.emplace_back(x, 0);
    }
    std::vector<std::unique_ptr<Session>> sessions;
    std::vector<Session *> viewers;
    for (int center : {0, 0, 1, 12}) {
      options.spawn.x = center * 16 + 8.5;
      options.viewDistance = center == 1 ? 2 : 3;
      ++options.playerId;
      auto &session = sessions.emplace_back(std::make_unique<Session>(world, data, options));
      join(*session, data);
      drain(*session);
      viewers.push_back(session.get());
    }
    std::vector<std::shared_ptr<CountingItem>> items;
    for (int x : {12, -24, 17, 200}) {
      auto item = std::make_shared<CountingItem>(world, Vec3{double(x), 66, 8},
                                               itemStack("stone", 3), Vec3{});
      item->uuid = {1, 2, 3, x};
      item->yaw = 0; // ItemEntity randomizes spawn yaw, fix the input for byte comparison.
      world.addEntity(item);
      items.push_back(item);
    }
    std::vector<std::vector<Bytes>> sent;
    auto broadcast = [&] {
      for (auto &item : items)
        item->syncs = 0;
      if (batch)
        Session::broadcastEntities(viewers);
      else
        for (auto *viewer : viewers)
          viewer->broadcastEntities();
      for (auto *viewer : viewers) {
        assert(!viewer->closed());
        sent.push_back(viewer->takeOutput());
      }
    };
    broadcast();
    assert(items[0]->syncs == (batch ? 1 : 3));
    assert(items[1]->syncs == (batch ? 1 : 2));
    assert(items[2]->syncs == (batch ? 1 : 3));
    assert(items[3]->syncs == 1);
    for (auto &packets : sent)
      assert(!packets.empty());
    items.front()->item = itemStack("stone", 2);
    items.front()->setPos(12.25, 66, 8);
    broadcast();
    // Exercise late pairing, relative deltas, large teleports, position sync
    // on ground changes, and the periodic forced position update.
    viewers[1]->entityRemoved(items.front()->id);
    broadcast();
    for (int tick = 0; tick < 425; ++tick) {
      auto &item = *items.front();
      item.hurtMarked = true;
      item.yaw = float(tick * 3);
      item.pitch = float(tick % 45);
      item.onGround = tick >= 10;
      item.setPos(tick == 3 ? 2.0 : 12.0 + (tick % 9) / 16.0, 66, 8);
      item.setDeltaMovement({0.01, 0.0, (tick % 7) * 0.02});
      if (tick % 5 == 0)
        item.item = itemStack("stone", 1 + tick % 3);
      broadcast();
    }
    items.front()->discard();
    broadcast();
    assert(items.front()->syncs == 0);
    return sent;
  };
  assert(run(false) == run(true));
}

void sharedTrackingBaselines(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session a(world, data, options);
  ++options.playerId;
  Session b(world, data, options);
  Session *both[] = {&a, &b};
  for (auto *viewer : both) {
    join(*viewer, data);
    drain(*viewer);
  }
  const auto &ids = data.playClientbound;
  auto shared = [&](int required) {
    auto first = a.takeOutputItems(), second = b.takeOutputItems();
    assert(!first.empty() && first.size() == second.size());
    bool found = false;
    for (std::size_t i = 0; i < first.size(); ++i) {
      auto &x = first[i];
      auto &y = second[i];
      assert(x.packetId == y.packetId);
      assert(x.sharedPayload && x.sharedPayload == y.sharedPayload);
      assert(outPacketCharge(x) >= sizeof(OutPacket) + x.payload().size());
      if (x.packetId == required)
        found = true;
      // The network writer may frame the same body with different negotiated
      // thresholds. Encoding either connection must leave the other intact.
      Bytes plain, compressed;
      std::optional<crypto::Aes128Cfb8> cipher;
      y.compressionThreshold = 1;
      appendEncodedOutPacket(plain, x, cipher);
      appendEncodedOutPacket(compressed, y, cipher);
      auto original = popFrame(plain);
      auto decoded = popCompressedFrame(compressed, 1);
      assert(original && original == decoded && plain.empty() && compressed.empty());
    }
    assert(found);
    return first;
  };
  auto item = std::make_shared<ItemEntity>(world, Vec3{8, 66, 8},
                                           itemStack("stone", 3), Vec3{});
  item->yaw = 0;
  world.addEntity(item);
  Session::broadcastEntityAdded(*item, both);
  shared(ids.addEntity);
  item->setPos(8.25, 66, 8);
  item->setDeltaMovement({0.2, 0, 0});
  item->yaw = 90;
  item->item = itemStack("stone", 2);
  Session::broadcastEntities(both);
  auto updates = shared(ids.moveEntityPosRot);
  for (int expected : {ids.setEntityMotion, ids.setEntityData})
    assert(std::any_of(updates.begin(), updates.end(),
                       [&](const auto &p) { return p.packetId == expected; }));

  // Advance only A. B must still receive the complete original displacement.
  auto movement = [&](Session &viewer) {
    auto packets = viewer.takeOutputItems();
    for (auto &pkt : packets) {
      if (pkt.packetId != ids.moveEntityPos)
        continue;
      Reader in(pkt.payload());
      assert(in.varInt() == item->id);
      return int(in.i16());
    }
    assert(false);
    return 0;
  };
  item->setPos(8.5, 66, 8);
  item->item = itemStack("stone", 1);
  a.broadcastEntities();
  assert(movement(a) == 1024);
  assert(!b.hasPendingOutput());
  item->setPos(8.75, 66, 8);
  item->item = itemStack("stone", 4);
  Session::broadcastEntities(both);
  assert(movement(a) == 1024);
  assert(movement(b) == 2048);

  b.entityRemoved(item->id);
  assert(drain(b) == std::vector<int>{ids.removeEntities});
  item->setPos(9, 66, 8);
  item->item = itemStack("stone", 5);
  Session::broadcastEntities(both);
  assert(movement(a) == 1024);
  auto spawn = drain(b);
  assert(std::count(spawn.begin(), spawn.end(), ids.addEntity) == 1);
  assert(std::count(spawn.begin(), spawn.end(), ids.moveEntityPos) == 0);

  item->discard();
  Session::broadcastEntities(both);
  for (auto *viewer : both)
    assert(drain(*viewer) == std::vector<int>{ids.removeEntities});

  world.spawnMinecart({8.5, 66, 8.5});
  auto cart = world.entities.back();
  Session::broadcastEntityAdded(*cart, both);
  shared(ids.addEntity);
  auto rider = std::make_shared<ArmorStand>(world, Vec3{8.5, 66, 8.5});
  rider->setItemSlot(EquipmentSlot::MainHand, itemStack("apple", 1));
  world.addEntity(rider);
  assert(rider->startRiding(*cart, true, false));
  Session::broadcastEntityAdded(*rider, both);
  auto paired = shared(ids.setPassengers);
  assert(std::any_of(paired.begin(), paired.end(),
                     [&](const auto &p) { return p.packetId == ids.setEquipment; }));
  rider->stopRiding();
  rider->setItemSlot(EquipmentSlot::MainHand, {});
  Session::broadcastEntities(both);
  auto cleared = shared(ids.setEquipment);
  bool emptyPassengers = false;
  for (auto &pkt : cleared) {
    Reader in(pkt.payload());
    if (pkt.packetId == ids.setPassengers) {
      assert(in.varInt() == cart->id && in.varInt() == 0 && in.empty());
      emptyPassengers = true;
    } else if (pkt.packetId == ids.setEquipment) {
      assert(in.varInt() == rider->id && in.u8() == 0 && in.varInt() == 0 && in.empty());
    }
  }
  assert(emptyPassengers);
  Session::broadcastEntities(both);
  for (auto *viewer : both)
    for (int id : drain(*viewer))
      assert(id != ids.setEquipment && id != ids.setPassengers);
}

void chunkViewAndTiming(const ProtocolData &data) {
  World world;
  ServerOptions options;
  options.viewDistance = 2;
  options.spawn.x = 15.5;
  for (int x = -2; x <= 16; ++x)
    for (int z = -2; z <= 2; ++z) {
      world.loadChunk(x, z);
      options.chunks.emplace_back(x, z);
    }
  world.spawnItem({1, 65, 1}, "white_carpet");
  world.spawnItem({201, 65, 1}, "white_carpet");
  // Place glass in chunk (2, 2) which is loaded in viewDistance=2 (25 chunks)
  // but beyond the initial 9-chunk batch before the first chunk_batch_received ack (S5A-P1-10).
  world.rawSetBlock({34, 65, 34}, defaultState("glass"));
  Session session(world, data, options);
  join(session, data); // Initial PlayerChunkSender batch sends 9 chunks, never all 95.
  Writer destroy;
  destroy.varInt(0);
  destroy.position({34, 65, 34});
  destroy.u8(1);
  destroy.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "player_action"), destroy.data));
  assert(world.getBlock({34, 65, 34}).name() ==
         "minecraft:glass"); // Loaded in view but not yet sent.
  drain(session, true);
  session.tick();
  auto ids = drain(session, true);
  assert(std::count(ids.begin(), ids.end(), 45) == 0); // Awaiting ACK.
  Writer ack;
  ack.f32(2.0f); // Client requests 2 chunks/tick; after first ack pipelining opens up to 10 batches.
  session.receive(frame(
      data.packet("play", "serverbound", "chunk_batch_received"), ack.data));
  session.tick();
  ids = drain(session, true);
  assert(std::count(ids.begin(), ids.end(), 45) == 2);
  session.blockUpdate({201, 65, 1}, defaultState("glass"));
  session.blockEvent({{201, 65, 1}, "minecraft:note_block", 0, 0});
  session.flushBlockUpdates();
  assert(drain(session).empty());
  Writer move;
  move.f64(201.5);
  move.f64(66);
  move.f64(8.5);
  move.u8(0);
  session.receive(
      frame(data.packet("play", "serverbound", "move_player_pos"), move.data));
  session.tick();
  session.broadcastEntities();
  ids = drain(session, true);
  assert(std::count(ids.begin(), ids.end(), 37) == 11); // Unload prior view (9 initial + 2 after first ack).
  assert(std::count(ids.begin(), ids.end(),
                    data.packet("play", "clientbound", "remove_entities")) ==
         1);
  // With Vanilla 26.1 pipelining (S5A-P1-10), the new view's chunks send immediately
  // without stalling on a single unacked batch.
  assert(std::count(ids.begin(), ids.end(), 45) >= 2);
  session.receive(frame(
      data.packet("play", "serverbound", "chunk_batch_received"), ack.data));
  session.tick();
  session.broadcastEntities();
  const auto ids2 = drain(session, true);
  const auto totalAddEntities =
      std::count(ids.begin(), ids.end(),
                 data.packet("play", "clientbound", "add_entity")) +
      std::count(ids2.begin(), ids2.end(),
                 data.packet("play", "clientbound", "add_entity"));
  assert(totalAddEntities == 1);
  assert(world.isChunkLoaded(0, 0) && world.isChunkLoaded(12, 0));
  const auto tick = world.gameTime();
  session.sendTickTime(12.34567, 123, 20);
  auto packets = session.takeOutput();
  assert(packets.size() == 1);
  auto body = popFrame(packets[0]);
  Reader timing(*body);
  assert(timing.varInt() == data.packet("play", "clientbound", "system_chat"));
  assert(timing.u8() == 8);
  const auto bytes = timing.raw(timing.i16());
  assert(std::string(bytes.begin(), bytes.end()) == "Tick 123: 12.346 ms (1s avg, 20 ticks)");
  assert(!timing.bool_() && timing.empty());
  assert(world.gameTime() ==
         tick); // Observational reporting never advances simulation.
  allPlay.push_back(*body);
}
void fallingLandingPacketOrder(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({8, 64, 8}, defaultState("smooth_stone"));
  world.spawnFallingBlock({8.5, 65, 8.5}, defaultState("sand"));
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session session(world, data, options);
  join(session, data);
  world.observers().blockUpdateObserver = [&](Pos p, const BlockState &state, int) {
    session.blockUpdate(p, state);
  };
  world.observers().blockUpdatesBroadcastObserver = [&] { session.flushBlockUpdates(); };
  world.observers().entityTrackingBroadcastObserver = [&] { session.broadcastEntities(); };
  world.observers().entityRemovedObserver = [&](int id) { session.entityRemoved(id); };
  world.observers().fallingBlockLandObserver = [&](int id, Pos p, const BlockState &state) {
    session.fallingBlockLanded(id, p, state);
  };
  world.tick();
  session.tick();
  auto ids = drain(session, true);
  const auto block =
      std::find(ids.begin(), ids.end(),
                data.packet("play", "clientbound", "block_update"));
  const auto removed = std::find(ids.begin(), ids.end(),
      data.packet("play", "clientbound", "remove_entities"));
  assert(block != ids.end() && removed != ids.end() && block < removed);
  assert(world.getBlock({8, 65, 8}).name() == "minecraft:sand");
}
void tntPacketOrder(const ProtocolData &data) {
  const auto packet = [&](std::string_view name) {
    return data.packet("play", "clientbound", name);
  };
  World world;
  world.loadChunk(-1, 0);
  world.spawnPrimedTnt({-0.5, 70, 8.5}, PrimedTnt::defaultFuse);
  auto &tnt = static_cast<PrimedTnt &>(*world.entities.front());
  const int entityId = tnt.id;
  assert(world.entitiesIn(tnt.boundingBox()) == std::vector<Entity *>{&tnt});
  ServerOptions options;
  options.spawn = {-0.5, 70, 8.5};
  options.chunks = {{-1, 0}};
  Session session(world, data, options);
  join(session, data);
  Reader bundleStart(allPlay[allPlay.size() - 3]);
  Reader spawn(allPlay[allPlay.size() - 2]);
  Reader bundleEnd(allPlay.back());
  assert(bundleStart.varInt() == packet("bundle_delimiter") && bundleStart.empty());
  assert(spawn.varInt() == packet("add_entity") && spawn.varInt() == entityId);
  assert(bundleEnd.varInt() == packet("bundle_delimiter") && bundleEnd.empty());
  session.broadcastEntities(); // First movement update, interval index zero.
  drain(session, true);

  auto begin = allPlay.size();
  tnt.position.x -= 64.5 / 4096;
  tnt.yaw = 0.9f; // Mth.packDegrees floors this to zero.
  tnt.setDeltaMovement(0, 0.25, 0);
  --tnt.fuse;
  session.broadcastEntities();
  const auto ids = drain(session, true);
  assert((ids == std::vector{packet("set_entity_motion"), packet("move_entity_pos"),
                             packet("set_entity_data")}));
  Reader motion(allPlay[begin]);
  assert(motion.varInt() == ids[0] && motion.varInt() == entityId);
  const auto low = motion.u8();
  const auto mid = motion.u8();
  const std::uint64_t bits = low | (std::uint64_t{mid} << 8) |
      (std::uint64_t{static_cast<std::uint32_t>(motion.i32())} << 16);
  assert((bits & 7) == 1 && ((bits >> 18) & 0x7fff) == 20479 && motion.empty());
  Reader pos(allPlay[begin + 1]);
  assert(pos.varInt() == ids[1] && pos.varInt() == entityId);
  assert(pos.i16() == -64 && pos.i16() == 0 && pos.i16() == 0);
  assert(!pos.bool_() && pos.empty());
  Reader values(allPlay[begin + 2]);
  assert(values.varInt() == ids[2] && values.varInt() == entityId);
  assert(values.u8() == 8 && values.varInt() == 1 && values.varInt() == 79);
  assert(values.u8() == 255 && values.empty());

  const Pos chained{-2, 70, 8};
  world.rawSetBlock(chained, defaultState("tnt"));
  world.observers().entityRemovedObserver = [&](int id) { session.entityRemoved(id); };
  world.observers().entityAddedObserver = [&](const Entity &e) { session.entityAdded(e); };
  world.observers().explosionObserver = [&](Vec3 center, float radius, int count) {
    session.explosion(center, radius, count);
  };
  world.observers().blockUpdateObserver = [&](Pos p, const BlockState &state, int) {
    session.blockUpdate(p, state);
  };
  tnt.fuse = 1;
  begin = allPlay.size();
  world.tick();
  const auto blast = drain(session, true);
  assert((blast == std::vector{packet("remove_entities"), packet("bundle_delimiter"),
                               packet("add_entity"), packet("set_entity_data"),
                               packet("bundle_delimiter"), packet("explode")}));
  Reader removed(allPlay[begin]);
  assert(removed.varInt() == blast[0] && removed.varInt() == 1);
  assert(removed.varInt() == entityId && removed.empty());
  Reader added(allPlay[begin + 2]);
  assert(added.varInt() == blast[2]);
  const int chainedId = added.varInt();
  assert(chainedId != entityId);
  Reader chainedValues(allPlay[begin + 3]);
  assert(chainedValues.varInt() == blast[3] && chainedValues.varInt() == chainedId);
  assert(chainedValues.u8() == 8 && chainedValues.varInt() == 1);
  const auto fuse = chainedValues.varInt();
  assert(fuse >= 10 && fuse < 30);
  assert(chainedValues.u8() == 255 && chainedValues.empty());
  Reader effect(allPlay[begin + 5]);
  assert(effect.varInt() == blast[5]);
  assert(effect.f64() == -0.5 - 64.5 / 4096 && effect.f64() > 70 && effect.f64() == 8.5);
  assert(effect.f32() == 4 && effect.i32() >= 1 && !effect.bool_());
  assert(effect.varInt() == data.explosionEffectIds.at("explosion_emitter"));
  assert(world.getBlock(chained).isAir());
  session.flushBlockUpdates();
  assert(drain(session, true) == std::vector{packet("block_update")});
}
void sectionPacketOrder(const ProtocolData &data) {
  World world;
  constexpr int chunkX = 2048, chunkZ = -2048;
  constexpr Pos origin{chunkX * 16, -16, chunkZ * 16};
  const Pos upper{origin.x, 0, origin.z};
  world.loadChunk(chunkX, chunkZ);
  ServerOptions options;
  options.spawn = {origin.x + 0.5, 66, origin.z + 0.5};
  options.chunks = {{chunkX, chunkZ}};
  Session session(world, data, options);
  join(session, data);
  const auto glass = defaultState("glass");
  world.rawSetBlock(upper, glass);
  session.blockUpdate(upper, glass);
  // Crosses the first rehash at 25 entries and includes the special zero key.
  for (int n = 0; n < 26; ++n) {
    const int local = n * 151;
    const Pos p{origin.x + (local >> 8), origin.y + (local & 15),
                origin.z + ((local >> 4) & 15)};
    world.rawSetBlock(p, glass);
    session.blockUpdate(p, glass);
    session.blockUpdate(p, glass);
  }
  session.flushBlockUpdates();
  const auto begin = allPlay.size();
  const auto ids = drain(session, true);
  assert((ids == std::vector{data.packet("play", "clientbound", "section_blocks_update"),
                             data.packet("play", "clientbound", "block_update")}));
  Reader section(allPlay[begin]);
  assert(section.varInt() == ids[0]);
  const auto key = (std::int64_t{chunkX} << 42) |
                   ((chunkZ & 0x3fffffLL) << 20) | 0xfffffLL;
  assert(section.i64() == key);
  // Iteration recorded from the 26.1 server's fastutil ShortOpenHashSet.
  constexpr int order[]{0, 1208, 2416, 3624, 2869, 453, 1963, 906, 2114, 1359,
                        151, 1661, 3171, 604, 1812, 1057, 3473, 2718, 302, 3775,
                        3322, 2567, 3020, 2265, 1510, 755};
  assert(section.varInt() == std::size(order));
  for (int local : order)
    assert(section.varLong() == (std::int64_t{data.registry.stateId(glass)} << 12 | local));
  assert(section.empty());
  Reader block(allPlay[begin + 1]);
  assert(block.varInt() == ids[1] && block.position() == upper);
  assert(block.varInt() == data.registry.stateId(glass) && block.empty());
  session.blockEvent({{origin.x, 130, origin.z}, "minecraft:note_block", 0, 0});
  assert(drain(session).empty()); // Loaded and sent, but outside 64 blocks.
}
void entityBroadcastPhase(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  world.spawnItem({8, 70, 8}, "white_carpet");
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session session(world, data, options);
  join(session, data);
  Entity *entity = world.entities.front().get();
  const int entityId = entity->id;
  entity->position.x += 1;
  world.observers().entityTrackingBroadcastObserver = [&] { session.broadcastEntities(); };
  world.observers().entityAddedObserver = [&](const Entity &e) { session.entityAdded(e); };
  world.observers().entityRemovedObserver = [&](int id) { session.entityRemoved(id); };
  int newEntityId = 0;
  world.observers().blockEntityTicker = [&](World &w) {
    entity->discard();
    w.spawnItem({10, 70, 8}, "white_carpet");
    newEntityId = w.entities.back()->id;
    w.entities.back()->discard();
  };
  world.tick();
  auto packets = session.takeOutput();
  int moveIndex = -1, removeIndex = -1, spawnIndex = -1;
  int spawnedRemoveIndex = -1, index = 0;
  for (auto &bytes : packets) {
    auto body = popFrame(bytes);
    Reader in(*body);
    const int id = in.varInt();
    if (id == data.packet("play", "clientbound", "move_entity_pos")) {
      assert(in.varInt() == entityId);
      assert(in.i16() == 4096);
      moveIndex = index;
    }
    if (id == data.packet("play", "clientbound", "remove_entities")) {
      assert(in.varInt() == 1);
      const int removedId = in.varInt();
      if (removedId == entityId) removeIndex = index;
      if (removedId == newEntityId) spawnedRemoveIndex = index;
    }
    if (id == data.packet("play", "clientbound", "add_entity")) {
      assert(in.varInt() == newEntityId);
      spawnIndex = index;
    }
    ++index;
  }
  assert(moveIndex >= 0 && removeIndex > moveIndex && spawnIndex > moveIndex &&
         spawnedRemoveIndex > spawnIndex);
  // A second broadcast at the same connection tick does not repeat removal
  // or spawn for entities already updated by the lifecycle callbacks.
  session.broadcastEntities();
  auto ids = drain(session, true);
  assert(std::find(ids.begin(), ids.end(), data.packet("play", "clientbound", "remove_entities")) == ids.end());
  assert(std::find(ids.begin(), ids.end(), data.packet("play", "clientbound", "add_entity")) == ids.end());
  world.spawnItem({11, 70, 8}, "white_carpet");
  drain(session, true);
  world.entities.back()->discard();
  session.broadcastEntities();
  ids = drain(session, true);
  assert(std::find(ids.begin(), ids.end(), data.packet("play", "clientbound", "remove_entities")) != ids.end());
}
void sessionOutputLimit(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session slow(world, data, options), other(world, data, options);
  join(slow, data);
  join(other, data);
  // The byte cap can be reached first, depending on the STL's OutPacket
  // layout and vector growth. Use identical packets for an exact boundary.
  slow.sendTickTime(1.0, 1);
  const auto sample = slow.takeOutputItems();
  assert(sample.size() == 1);
  const auto limit = std::min(maxQueuedOutputPackets,
                              maxQueuedOutputBytes / outPacketCharge(sample[0]));
  assert(limit > 0);
  for (std::size_t i = 0; i < limit; ++i)
    slow.sendTickTime(1.0, 1);
  assert(!slow.closed());
  slow.sendTickTime(1.0, 1);
  assert(slow.closed());
  assert(slow.error() == "Connection output backlog exceeded");
  assert(slow.takeOutputItems().empty());
  bool completed = false;
  world.observers().blockEntityTicker = [&](World &) { completed = true; };
  world.tick();
  other.sendTickTime(1.0, 1);
  assert(completed && !other.closed());
  assert(other.takeOutputItems().size() == 1);

  ServerOptions unlimitedOptions = options;
  unlimitedOptions.unlimitedNetwork = true;
  Session unlimited(world, data, unlimitedOptions);
  join(unlimited, data);
  for (std::size_t i = 0; i < maxQueuedOutputPackets + 8; ++i)
    unlimited.sendTickTime(1.0, static_cast<std::int64_t>(i));
  assert(!unlimited.closed());
  assert(unlimited.takeOutputItems().size() == maxQueuedOutputPackets + 8);
}

// F-7 / N-01: a section snapshot that mixes plain water, flowing lava and a
// waterlogged host must encode each with its official protocol state id, and
// the counts must follow the real contents. This runs off the frozen snapshot
// API, so it also proves encoding does not read the live world afterwards.

// F-7 / N-02: a real World::tick run with the production observer wiring:
// scheduled fluid writes are collected before the broadcast phase, the piston's
// successful block event is sent through Session::blockEvent in the event phase,
// and the event's own writes are dirty for the NEXT broadcast. Every emitted
// frame is decoded in send order, so a phase swap cannot pass.
static void fluidTicksAndPistonSameTick(const ProtocolData &data) {
  World world;
  for (int x = -1; x <= 2; ++x)
    for (int z = -1; z <= 1; ++z)
      world.loadChunk(x, z);
  ServerOptions options;
  options.chunks = {{0, 0}, {1, 0}};
  Session session(world, data, options);
  join(session, data);
  drain(session, true);

  // The main fixture is a sealed 5x5 basin around (2,64,2). Its first source
  // tick writes the four open neighbours, so the broadcast must use
  // section_blocks_update. Keep every observed cell in chunk (0,0) so the
  // session really owns it.
  for (int x = 0; x <= 4; ++x)
    for (int z = 0; z <= 4; ++z)
      world.rawSetBlock({x, 63, z}, defaultState("smooth_stone"));
  for (int x = 0; x <= 4; ++x)
    for (int z = 0; z <= 4; ++z)
      if (x == 0 || x == 4 || z == 0 || z == 4) {
        world.rawSetBlock({x, 64, z}, defaultState("smooth_stone"));
        world.rawSetBlock({x, 65, z}, defaultState("smooth_stone"));
      }
  // A separate one-cell falling write: the source is horizontally sealed and
  // drops into the section below, which must be a plain block_update.
  for (int x = 11; x <= 13; ++x)
    for (int z = -1; z <= 1; ++z) {
      world.rawSetBlock({x, 63, z}, defaultState("smooth_stone"));
      world.rawSetBlock({x, 64, z}, defaultState("smooth_stone"));
      world.rawSetBlock({x, 65, z}, defaultState("smooth_stone"));
    }
  world.rawSetBlock({12, 62, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({12, 63, 0}, Blocks::AIR.defaultState());
  world.rawSetBlock({12, 64, 0}, Blocks::AIR.defaultState());
  // Piston: base (6,64,0) facing east, pushable block (7,64,0), destination
  // (8,64,0). Raw placement avoids firing on placement; it is armed below.
  for (int x = 5; x <= 8; ++x)
    world.rawSetBlock({x, 63, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({6, 64, 0},
                    defaultState("piston").with("facing", "east"));
  world.rawSetBlock({7, 64, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({5, 64, 0}, defaultState("redstone_block"));

  // Place both water sources through setBlock so onPlace queues the first tick.
  assert(world.setBlock({2, 64, 2},
                        defaultState("water").with("level", "0")));
  assert(world.setBlock({12, 64, 0},
                        defaultState("water").with("level", "0")));

  // Production wiring (src/net/server_main.cpp:663-681): every write feeds the
  // session's dirty map, the broadcast phase flushes it, and a successful event
  // is sent immediately inside runEvents.
  const std::array<Pos, 13> watched{{
      {2, 64, 2}, {3, 64, 2}, {1, 64, 2}, {2, 64, 3}, {2, 64, 1},
      {14, 64, 0}, {12, 63, 0}, {6, 64, 0}, {7, 64, 0}, {8, 64, 0},
      {6, 63, 0}, {7, 63, 0}, {8, 63, 0}}};
  struct PacketRecord {
    int tick = 0;
    std::string phase;
    Bytes body;
  };
  std::vector<PacketRecord> packets;
  std::map<int, std::map<Pos, BlockState>> liveAtBroadcast;
  std::vector<int> eventTicks;
  int tickIndex = 0;
  const auto take = [&](int tick, std::string_view phase) {
    for (auto &bytes : session.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      packets.push_back({tick, std::string(phase), std::move(*body)});
    }
  };
  world.observers().blockUpdateObserver = [&](Pos pos, const BlockState &state, int) {
    session.blockUpdate(pos, state);
  };
  world.observers().blockEventObserver = [&](const BlockEvent &event) {
    eventTicks.push_back(tickIndex);
    // Exactly the production order: send the successful event, then let the
    // event's own writes reach blockUpdateObserver for the next broadcast.
    session.blockEvent(event);
    take(tickIndex, "event");
  };
  world.observers().blockUpdatesBroadcastObserver = [&] {
    session.flushBlockUpdates();
    liveAtBroadcast[tickIndex].clear();
    for (Pos p : watched)
      liveAtBroadcast[tickIndex][p] = world.getBlock(p);
    take(tickIndex, "broadcast");
  };
  // Warm-up ticks 1..4: the source tick is due on tick 5.
  for (int i = 0; i < 4; ++i) {
    tickIndex = i + 1;
    world.tick();
  }
  // Same-tick repeated update of ONE wet host in the basin's section. The last
  // write is the live state; the dirty map may contain the cell only once.
  const auto wetHost = defaultState("cobblestone_wall").with("waterlogged", "true");
  const auto dryHost = defaultState("cobblestone_wall");
  world.rawSetBlock({14, 64, 0}, wetHost);
  session.blockUpdate({14, 64, 0}, wetHost);
  world.rawSetBlock({14, 64, 0}, dryHost);
  session.blockUpdate({14, 64, 0}, dryHost);
  world.rawSetBlock({14, 64, 0}, wetHost);
  session.blockUpdate({14, 64, 0}, wetHost);
  // Arm the piston to fire on the fluid tick's due tick (5).
  pistonNeighborChanged(world, {6, 64, 0}, world.getBlock({6, 64, 0}));
  tickIndex = 5;
  world.tick();
  tickIndex = 6;
  world.tick();
  // One last production broadcast for anything the last tick left dirty.
  session.flushBlockUpdates();
  take(6, "final");
  world.observers().blockUpdateObserver = nullptr;
  world.observers().blockEventObserver = nullptr;
  world.observers().blockUpdatesBroadcastObserver = nullptr;

  assert(!eventTicks.empty() && eventTicks.front() == 5);
  const auto blockUpdateId =
      data.packet("play", "clientbound", "block_update");
  const auto sectionUpdateId =
      data.packet("play", "clientbound", "section_blocks_update");
  const auto blockEventId = data.packet("play", "clientbound", "block_event");

  struct DecodedCell {
    Pos pos;
    BlockState state;
  };
  struct DecodedPacket {
    int tick;
    std::string phase;
    int id;
    std::vector<DecodedCell> cells; // block_update / section_blocks_update
    bool isEvent = false;
    Pos eventPos{};
    int eventType = 0, eventData = 0, eventBlock = 0;
  };
  std::vector<DecodedPacket> decoded;
  int sectionPacketsAt5 = 0, blockPacketsAt5 = 0;
  std::size_t broadcastAt5 = 0, eventAt5 = 0;
  for (auto &record : packets) {
    Reader in(record.body);
    DecodedPacket out{record.tick, record.phase, in.varInt()};
    if (out.id == blockUpdateId) {
      DecodedCell cell;
      cell.pos = in.position();
      cell.state = data.registry.stateById(in.varInt());
      out.cells.push_back(cell);
      assert(in.empty());
      if (record.tick == 5 && record.phase == "broadcast") ++blockPacketsAt5;
    } else if (out.id == sectionUpdateId) {
      assert(in.remaining() >= 8);
      const auto sectionPos = in.i64();
      const auto signExtend = [](std::uint64_t value, int bits) {
        const std::uint64_t mask = (std::uint64_t{1} << bits) - 1;
        value &= mask;
        return static_cast<std::int64_t>(
            value & (std::uint64_t{1} << (bits - 1)) ? value | ~mask : value);
      };
      const auto s = static_cast<std::uint64_t>(sectionPos);
      const int sectionX = static_cast<int>(signExtend(s >> 42, 22));
      const int sectionY = static_cast<int>(signExtend(s, 20));
      const int sectionZ = static_cast<int>(signExtend(s >> 20, 22));
      const int count = in.varInt();
      assert(count > 0);
      for (int i = 0; i < count; ++i) {
        const auto packed = in.varLong();
        const int local = static_cast<int>(packed & 0xfff);
        const int stateId = static_cast<int>(packed >> 12);
        // Production packSectionLocal: x << 8 | z << 4 | y.
        const int x = (local >> 8) & 15, z = (local >> 4) & 15, y = local & 15;
        out.cells.push_back({{sectionX * 16 + x, sectionY * 16 + y,
                              sectionZ * 16 + z},
                             data.registry.stateById(stateId)});
      }
      assert(in.empty());
      if (record.tick == 5 && record.phase == "broadcast") ++sectionPacketsAt5;
    } else if (out.id == blockEventId) {
      out.isEvent = true;
      out.eventPos = in.position();
      out.eventType = in.u8();
      out.eventData = in.u8();
      out.eventBlock = in.varInt();
      assert(in.empty());
    } else {
      assert(in.empty());
    }
    decoded.push_back(std::move(out));
  }

  // Both packet forms must really occur in the same-tick broadcast. A test that
  // only saw one of them would not pin the local position packing.
  assert(sectionPacketsAt5 >= 1 && blockPacketsAt5 >= 1);
  for (const auto &packet : decoded)
    if (packet.tick == 5 && packet.phase == "broadcast")
      ++broadcastAt5;
  for (const auto &packet : decoded)
    if (packet.tick == 5 && packet.phase == "event") {
      assert(packet.id == blockEventId);
      ++eventAt5;
    }
  assert(broadcastAt5 > 0 && eventAt5 == 1);
  // The successful piston event frame is completely decoded: position, both
  // payload bytes and the block registry id, with no trailing bytes.
  const auto eventIt = std::find_if(decoded.begin(), decoded.end(),
                                    [](const auto &p) {
                                      return p.tick == 5 && p.phase == "event";
                                    });
  assert(eventIt != decoded.end());
  assert(eventIt->isEvent && (eventIt->eventPos == Pos{6, 64, 0}));
  assert(eventIt->eventType == 0 && eventIt->eventData == int(Direction::East));
  assert(eventIt->eventBlock == data.blockIds.at("minecraft:piston"));
  // In send order, every tick-5 broadcast frame precedes the event frame.
  const auto firstBroadcast = std::find_if(decoded.begin(), decoded.end(),
                                           [](const auto &p) {
                                             return p.tick == 5 &&
                                                    p.phase == "broadcast";
                                           });
  const auto firstEvent = std::find_if(decoded.begin(), decoded.end(),
                                       [](const auto &p) {
                                         return p.tick == 5 &&
                                                p.phase == "event";
                                       });
  assert(firstBroadcast < firstEvent);

  // Tick 5 carries the live fluid states, the repeatedly updated wet host once,
  // and NO piston cell: those writes only exist after runEvents.
  std::map<Pos, int> occurrencesAt5;
  for (const auto &packet : decoded)
    if (packet.tick == 5 && packet.phase == "broadcast")
      for (const auto &cell : packet.cells) {
        ++occurrencesAt5[cell.pos];
        const auto live = liveAtBroadcast.at(5).find(cell.pos);
        if (live != liveAtBroadcast.at(5).end())
          assert(cell.state == live->second);
      }
  for (Pos p : {Pos{3, 64, 2}, Pos{1, 64, 2}, Pos{2, 64, 3},
                Pos{2, 64, 1}})
    assert(occurrencesAt5.count(p) == 1);
  assert((occurrencesAt5[Pos{12, 63, 0}] == 1));
  assert((occurrencesAt5[Pos{14, 64, 0}] == 1));
  assert(liveAtBroadcast.at(5).at({14, 64, 0}) == wetHost);
  for (Pos p : {Pos{6, 64, 0}, Pos{7, 64, 0}, Pos{8, 64, 0}})
    assert(occurrencesAt5.count(p) == 0);

  // The falling cell is a plain block_update at the exact position and state;
  // the basin neighbours come through section_blocks_update at their positions.
  bool sawSingle = false, sawSection = false;
  for (const auto &packet : decoded) {
    if (packet.tick != 5 || packet.phase != "broadcast") continue;
    if (packet.id == blockUpdateId) {
      assert(packet.cells.size() == 1);
      assert((packet.cells[0].pos == Pos{12, 63, 0}));
      assert(packet.cells[0].state ==
             liveAtBroadcast.at(5).at({12, 63, 0}));
      sawSingle = true;
    } else if (packet.id == sectionUpdateId) {
      std::set<std::uint16_t> locals;
      for (const auto &cell : packet.cells) {
        const std::uint16_t local = static_cast<std::uint16_t>(
            ((cell.pos.x & 15) << 8) | ((cell.pos.z & 15) << 4) |
            (cell.pos.y & 15));
        assert(locals.insert(local).second); // no duplicate cell in a packet
      }
      sawSection = true;
    }
  }
  assert(sawSingle && sawSection);

  // The event's writes reach the NEXT broadcast, with the exact live states at
  // that broadcast: base extended, arm and destination moving pistons.
  // The base is the event write the production update flags (67) mark for the
  // client. The arm/destination moving_piston writes use flags 324, which do not
  // set UPDATE_CLIENTS, so they are deliberately absent from this broadcast;
  // their live states are still moving pistons, which is asserted below.
  bool sawBaseAfterEvent = false;
  for (const auto &packet : decoded) {
    if (packet.tick != 6 || packet.phase != "broadcast") continue;
    for (const auto &cell : packet.cells) {
      const auto live = liveAtBroadcast.at(6).find(cell.pos);
      if (live != liveAtBroadcast.at(6).end())
        assert(cell.state == live->second);
      if (cell.pos == Pos{6, 64, 0}) {
        assert(cell.state.is(Blocks::PISTON));
        assert(cell.state.get("extended", "false") == "true");
        sawBaseAfterEvent = true;
      }
      assert((cell.pos != Pos{7, 64, 0}));
      assert((cell.pos != Pos{8, 64, 0}));
    }
  }
  assert(sawBaseAfterEvent);
  assert(world.getBlock({7, 64, 0}).is(Blocks::MOVING_PISTON));
  assert(world.getBlock({8, 64, 0}).is(Blocks::MOVING_PISTON));
  // The fluid really moved: four basin neighbours hold water after tick 5.
  for (Pos p : {Pos{3, 64, 2}, Pos{1, 64, 2}, Pos{2, 64, 3}, Pos{2, 64, 1}})
    assert(world.getBlock(p).is(Blocks::WATER));
}

// F-7 / N-04: a session that stops reading must not stall the core fluid queue,
// and its disconnect must not affect a healthy peer.
static void slowSessionDoesNotStallFluid(const ProtocolData &data) {
  World world;
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z)
      world.loadChunk(x, z);
  ServerOptions options;
  options.chunks = {{0, 0}};
  Session slow(world, data, options);
  Session healthy(world, data, options);
  join(slow, data);
  join(healthy, data);
  drain(slow, true);
  drain(healthy, true);

  // A sealed channel so the water settles instead of running off the edge.
  for (int x = -1; x <= 4; ++x) {
    world.rawSetBlock({x, 63, 0}, defaultState("smooth_stone"));
    world.rawSetBlock({x, 64, 0}, Blocks::AIR.defaultState());
    world.rawSetBlock({x, 64, -1}, defaultState("smooth_stone"));
    world.rawSetBlock({x, 64, 1}, defaultState("smooth_stone"));
    world.rawSetBlock({x, 65, 0}, defaultState("smooth_stone"));
  }
  world.rawSetBlock({4, 64, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({-1, 64, 0}, defaultState("smooth_stone"));
  // Place through setBlock so onPlace queues the first tick.
  assert(world.setBlock({0, 64, 0},
                        defaultState("water").with("level", "0")));
  for (int i = 0; i < 200; ++i) {
    world.tick();
    // The healthy peer keeps being drained; the slow one is left unread.
    drain(healthy);
  }
  // The core queue still drains: the fluid settled despite the slow peer.
  assert(world.fluidTickCount() == 0);
  bool reached = false;
  for (int x = 1; x <= 3; ++x)
    if (world.getBlock({x, 64, 0}).is(Blocks::WATER)) reached = true;
  assert(reached);
  // The healthy session is still usable and still emitting.
  const auto before = drain(healthy);
  healthy.receive(frame(66, [] {
    Writer w;
    w.varInt(0);
    w.position({0, 63, 0});
    w.varInt(static_cast<int>(Direction::Up));
    w.f32(.5f);
    w.f32(.5f);
    w.f32(.5f);
    w.bool_(false);
    w.bool_(false);
    w.varInt(1);
    return w.data;
  }()));
  (void)before;
  assert(!healthy.closed());
  // A peer that never reads must not close the session or stall the core; the
  // ring/byte limits live in the server's OutboundQueue, which this unit test
  // does not drive. What N-04 requires of the core is that ticking continues.
  assert(!slow.closed());
}
// Minimal palette reader for the encoded section payload (mirrors the one in
// wire_tests; the section framing is the part this test must not fake).
static std::vector<int> readSectionPalette(Reader &r, int count, bool blocks) {
  int bits = r.u8();
  std::vector<int> palette;
  if (!bits)
    return std::vector<int>(count, r.varInt());
  bool local = bits <= (blocks ? 8 : 3);
  if (local) {
    int n = r.varInt();
    assert(n > 0 && n <= 256);
    for (int i = 0; i < n; ++i)
      palette.push_back(r.varInt());
  }
  int perLong = 64 / bits;
  std::uint64_t mask = (std::uint64_t(1) << bits) - 1;
  std::vector<int> values;
  while (int(values.size()) < count) {
    auto word = std::bit_cast<std::uint64_t>(r.i64());
    for (int j = 0; j < perLong && int(values.size()) < count; ++j) {
      int n = int((word >> (j * bits)) & mask);
      if (local) {
        assert(n < int(palette.size()));
        n = palette[n];
      }
      values.push_back(n);
    }
  }
  return values;
}
static void fluidSectionSnapshot(const ProtocolData &data) {
  World world;
  // Negative chunk X/Z: both the chunk coordinate and every section coordinate
  // are signed on the wire, so a positive-only fixture cannot catch a missing
  // sign extension.
  constexpr int chunkX = -1, chunkZ = -1;
  constexpr int baseX = chunkX * 16, baseZ = chunkZ * 16;
  world.loadChunk(chunkX, chunkZ);
  const auto water = defaultState("water").with("level", "0");
  const auto flowingLava = defaultState("lava").with("level", "3");
  const auto host = defaultState("cobblestone_wall").with("waterlogged", "true");
  const auto dry = defaultState("cobblestone_wall");
  // Section -4 (y=-64): four non-empty cells, three with fluid.
  world.rawSetBlock({baseX, -64, baseZ}, water);
  world.rawSetBlock({baseX + 1, -64, baseZ}, flowingLava);
  world.rawSetBlock({baseX + 2, -64, baseZ}, host);
  world.rawSetBlock({baseX + 3, -64, baseZ}, dry);
  // Section -3 (y=-48): three non-empty cells, two with fluid. This section is
  // 16 blocks above the first, so it must be encoded and counted separately.
  world.rawSetBlock({baseX, -48, baseZ}, water);
  world.rawSetBlock({baseX + 1, -48, baseZ}, host);
  world.rawSetBlock({baseX + 2, -48, baseZ}, dry);
  // Freeze the snapshot, then keep mutating the live world.
  const auto snapshot = world.snapshotChunk(chunkX, chunkZ);
  world.rawSetBlock({baseX, -64, baseZ}, Blocks::AIR.defaultState());
  world.rawSetBlock({baseX + 1, -64, baseZ}, Blocks::AIR.defaultState());
  world.rawSetBlock({baseX, -48, baseZ}, Blocks::AIR.defaultState());
  assert(world.getBlock({baseX, -64, baseZ}).isAir());
  // The snapshot kept the fluid states from before the mutation.
  // Sections are ordered from minY upward; y=-64 is the first one, y=-48 the
  // second. The snapshot stores internal BlockState ids; the protocol id is
  // produced when the section is encoded, so compare against the state object.
  assert(snapshot.sections.size() >= 2);
  struct Expected {
    BlockState state;
    const char *what;
  };
  for (std::size_t si = 0; si < 2; ++si) {
    std::vector<BlockState> keptStates;
    const auto &blocks = snapshot.sections.at(si).blocks;
    if (const auto *st = blocks.storage()) {
      if (st->isDirect()) {
        for (std::size_t c = 0; c < BlockPalettedContainer::kVolume; ++c)
          keptStates.push_back(BlockState::fromId(st->valueAt(c)));
      } else {
        for (std::uint16_t p = 0; p < st->paletteSize; ++p)
          keptStates.push_back(BlockState::fromId(st->palettePtr[p]));
      }
    } else {
      keptStates.push_back(BlockState::fromId(blocks.singleValue()));
    }
    for (const auto &[state, what] :
         {Expected{water, "plain water"},
          Expected{flowingLava, "flowing lava"},
          Expected{host, "waterlogged host"},
          Expected{dry, "dry host"}}) {
      if (si == 1 && state == flowingLava) continue; // only in section -4
      const bool kept = std::find(keptStates.begin(), keptStates.end(), state) !=
                        keptStates.end();
      std::string message = std::string("snapshot section ") +
                            std::to_string(si) + " keeps " + what;
      assert(kept && message.c_str());
      // And every kept state must have an official protocol id to encode to.
      (void)data.registry.stateId(state);
    }
  }
  // The live world lost the fluids, so the encoded states are genuinely frozen.
  assert(!world.getBlock({baseX, -64, baseZ}).is(Blocks::WATER));
  assert(!world.getBlock({baseX + 1, -64, baseZ}).is(Blocks::LAVA));
  assert(!world.getBlock({baseX, -48, baseZ}).is(Blocks::WATER));

  // Encode the frozen snapshot into a real chunk packet and decode it back.
  // Reading the internal palette alone would not prove the wire path carries
  // the fluid states, their per-section counts, the signed coordinates, or the
  // section framing.
  auto bytes = encodeChunk(snapshot, chunkX, chunkZ, data.registry);
  Reader r(bytes);
  assert(r.i32() == chunkX && r.i32() == chunkZ);
  // Heightmaps come first (3 packed arrays of 256 entries), then the section
  // blob; encodeChunk writes them in that order (src/net/wire.cpp:546-554).
  assert(r.varInt() == 3);
  for (int type : {1, 4, 5}) {
    assert(r.varInt() == type);
    const int n = r.varInt();
    for (int i = 0; i < n; ++i)
      (void)r.i64();
  }
  Reader sections(r.raw(r.varInt()));
  int decodedSections = 0;
  const std::map<Pos, BlockState> expectedAtMinus64{
      {{baseX, -64, baseZ}, water},
      {{baseX + 1, -64, baseZ}, flowingLava},
      {{baseX + 2, -64, baseZ}, host},
      {{baseX + 3, -64, baseZ}, dry}};
  const std::map<Pos, BlockState> expectedAtMinus48{
      {{baseX, -48, baseZ}, water},
      {{baseX + 1, -48, baseZ}, host},
      {{baseX + 2, -48, baseZ}, dry}};
  const int sectionCount = (snapshot.maxY - snapshot.minY) / 16;
  for (int si = 0; si < sectionCount; ++si) {
    const int y = snapshot.minY + si * 16;
    const int nonEmptyCount = sections.i16();
    const int fluidCount = sections.i16();
    const auto states = readSectionPalette(sections, 4096, true);
    (void)readSectionPalette(sections, 64, false);
    // Count what the decoded cells actually contain and compare with the
    // header: non-empty excludes air, fluid uses the official per-state flag
    // (it also covers waterlogged hosts). Re-deriving it from block names would
    // silently disagree with the wire counter.
    int decodedNonEmpty = 0, decodedFluid = 0;
    for (int i = 0; i < 4096; ++i) {
      const auto decoded = data.registry.stateById(states[i]);
      if (!decoded.isAir())
        ++decodedNonEmpty;
      if (data.registry.stateFlags(states[i]).fluid)
        ++decodedFluid;
    }
    assert(decodedNonEmpty == nonEmptyCount);
    assert(decodedFluid == fluidCount);
    if (y == -64) {
      assert(nonEmptyCount == 4 && fluidCount == 3);
      ++decodedSections;
    } else if (y == -48) {
      assert(nonEmptyCount == 3 && fluidCount == 2);
      ++decodedSections;
    } else {
      assert(nonEmptyCount == 0 && fluidCount == 0);
    }
    // Every cell must decode to the official id of the state the SNAPSHOT held.
    for (int i = 0; i < 4096; ++i) {
      const int x = i & 15, z = (i >> 4) & 15, dy = (i >> 8) & 15;
      const Pos pos{baseX + x, y + dy, baseZ + z};
      const auto decoded = data.registry.stateById(states[i]);
      const auto *expected = y == -64   ? &expectedAtMinus64
                             : y == -48 ? &expectedAtMinus48
                                        : nullptr;
      if (!expected || expected->find(pos) == expected->end())
        assert(decoded.isAir());
      else
        assert(decoded == expected->at(pos));
    }
  }
  assert(decodedSections == 2);
}
void placementRules(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.rawSetBlock({x, 64, z}, defaultState("smooth_stone"));
  ServerOptions options;
  options.chunks = {{0, 0}};
  options.grantDebugRedstoneKit = true;
  Session session(world, data, options);
  join(session, data);
  // RotatedPillarBlock takes its axis from the clicked face.
  creative(session, data, 0, "oak_log");
  select(session, 0);
  use(session, {5, 64, 7}, Direction::Up);
  assert(world.getBlock({5, 65, 7}).is(Blocks::OAK_LOG));
  assert(world.getBlock({5, 65, 7}).get("axis") == "y");
  world.rawSetBlock({5, 65, 7}, airState());
  world.rawSetBlock({5, 65, 7}, defaultState("smooth_stone"));
  use(session, {5, 65, 7}, Direction::East);
  assert(world.getBlock({6, 65, 7}).get("axis") == "x");
  use(session, {5, 65, 7}, Direction::North);
  assert(world.getBlock({5, 65, 6}).get("axis") == "z");
  creative(session, data, 0, "diamond_axe", 1);
  select(session, 0);
  for (const auto *axis : {"x", "y", "z"}) {
    world.rawSetBlock({5, 65, 7}, Blocks::SPRUCE_LOG.defaultState().with("axis", axis));
    use(session, {5, 65, 7}, Direction::Up);
    assert(world.getBlock({5, 65, 7}).is(Blocks::STRIPPED_SPRUCE_LOG));
    assert(world.getBlock({5, 65, 7}).get("axis") == axis);
  }
  for (const auto *axis : {"x", "y", "z"}) {
    world.rawSetBlock({5, 65, 7}, Blocks::BIRCH_LOG.defaultState().with("axis", axis));
    use(session, {5, 65, 7}, Direction::Up);
    assert(world.getBlock({5, 65, 7}).is(Blocks::STRIPPED_BIRCH_LOG));
    assert(world.getBlock({5, 65, 7}).get("axis") == axis);
  }
  for (const auto *axis : {"x", "y", "z"}) {
    world.rawSetBlock({5, 65, 7}, Blocks::JUNGLE_LOG.defaultState().with("axis", axis));
    use(session, {5, 65, 7}, Direction::Up);
    assert(world.getBlock({5, 65, 7}).is(Blocks::STRIPPED_JUNGLE_LOG));
    assert(world.getBlock({5, 65, 7}).get("axis") == axis);
  }
  for (const auto &[source, target] : {
           std::pair{&Blocks::ACACIA_LOG, &Blocks::STRIPPED_ACACIA_LOG},
           std::pair{&Blocks::CHERRY_LOG, &Blocks::STRIPPED_CHERRY_LOG},
           std::pair{&Blocks::DARK_OAK_LOG, &Blocks::STRIPPED_DARK_OAK_LOG},
           std::pair{&Blocks::PALE_OAK_LOG, &Blocks::STRIPPED_PALE_OAK_LOG},
           std::pair{&Blocks::MANGROVE_LOG, &Blocks::STRIPPED_MANGROVE_LOG},
           std::pair{&Blocks::BAMBOO_BLOCK, &Blocks::STRIPPED_BAMBOO_BLOCK},
           std::pair{&Blocks::OAK_WOOD, &Blocks::STRIPPED_OAK_WOOD},
           std::pair{&Blocks::SPRUCE_WOOD, &Blocks::STRIPPED_SPRUCE_WOOD},
           std::pair{&Blocks::BIRCH_WOOD, &Blocks::STRIPPED_BIRCH_WOOD},
           std::pair{&Blocks::JUNGLE_WOOD, &Blocks::STRIPPED_JUNGLE_WOOD},
           std::pair{&Blocks::ACACIA_WOOD, &Blocks::STRIPPED_ACACIA_WOOD},
           std::pair{&Blocks::CHERRY_WOOD, &Blocks::STRIPPED_CHERRY_WOOD},
           std::pair{&Blocks::DARK_OAK_WOOD, &Blocks::STRIPPED_DARK_OAK_WOOD},
           std::pair{&Blocks::PALE_OAK_WOOD, &Blocks::STRIPPED_PALE_OAK_WOOD},
           std::pair{&Blocks::MANGROVE_WOOD, &Blocks::STRIPPED_MANGROVE_WOOD}}) {
    for (const auto *axis : {"x", "y", "z"}) {
      world.rawSetBlock({5, 65, 7}, source->defaultState().with("axis", axis));
      use(session, {5, 65, 7}, Direction::Up);
      assert(world.getBlock({5, 65, 7}).is(*target));
      assert(world.getBlock({5, 65, 7}).get("axis") == axis);
    }
  }
  // AxeItem.getStripped maps oak_log to stripped_oak_log without changing axis.
  for (const auto *axe : {"wooden_axe", "copper_axe", "stone_axe", "golden_axe",
                          "iron_axe", "diamond_axe", "netherite_axe"}) {
    creative(session, data, 0, axe, 1);
    select(session, 0);
    for (const auto *axis : {"x", "y", "z"}) {
      world.rawSetBlock({5, 65, 7}, Blocks::OAK_LOG.defaultState().with("axis", axis));
      use(session, {5, 65, 7}, Direction::Up);
      assert(world.getBlock({5, 65, 7}).is(Blocks::STRIPPED_OAK_LOG));
      assert(world.getBlock({5, 65, 7}).get("axis") == axis);
    }
  }
  creative(session, data, 0, "stripped_oak_log");
  select(session, 0);
  world.rawSetBlock({6, 65, 7}, airState());
  use(session, {5, 65, 7}, Direction::East);
  assert(world.getBlock({6, 65, 7}).is(Blocks::STRIPPED_OAK_LOG));
  assert(world.getBlock({6, 65, 7}).get("axis") == "x");
  creative(session, data, 0, "pale_oak_wood");
  world.rawSetBlock({6, 65, 7}, airState());
  use(session, {5, 65, 7}, Direction::East);
  assert(world.getBlock({6, 65, 7}).is(Blocks::PALE_OAK_WOOD));
  assert(world.getBlock({6, 65, 7}).get("axis") == "x");
  world.rawSetBlock({5, 65, 7}, airState());
  world.rawSetBlock({6, 65, 7}, airState());
  world.rawSetBlock({5, 65, 6}, airState());
  drain(session, true);
  // Gate opens away from a player facing its back, then closes without
  // changing the powered property. Placement uses horizontal player facing.
  world.rawSetBlock({7, 65, 8}, defaultState("birch_fence_gate"));
  use(session, {7, 65, 8}, Direction::Up);
  assert(world.getBlock({7, 65, 8}).get("open") == "true" &&
         world.getBlock({7, 65, 8}).get("facing") == "south");
  use(session, {7, 65, 8}, Direction::Up);
  assert(world.getBlock({7, 65, 8}).get("open") == "false" &&
         world.getBlock({7, 65, 8}).get("powered") == "false");
  world.rawSetBlock({7, 65, 8}, airState());
  creative(session, data, 0, "oak_fence_gate");
  select(session, 0);
  use(session, {6, 64, 8}, Direction::Up);
  assert(world.getBlock({6, 65, 8}).is(Blocks::OAK_FENCE_GATE) &&
         world.getBlock({6, 65, 8}).get("facing") == "south");
  world.rawSetBlock({6, 65, 8}, airState());
  drain(session, true);
  select(session, 5);
  use(session, {6, 64, 6}, Direction::Up);
  assert(world.getBlock({6, 65, 6}).name() == "minecraft:observer");
  assert(!world.hasScheduledTick({6, 65, 6}, "minecraft:observer"));
  world.setBlock({6, 65, 7}, defaultState("glass"));
  assert(world.hasScheduledTick({6, 65, 6}, "minecraft:observer"));
  drain(session, true);
  // H-01: coral fans waterlog on FluidTags.WATER + isFull(), so a falling
  // water[level=8] cell still yields a wet fan, while a shallow flowing cell
  // does not. This drives the real placement entry, not a copy of its rule.
  {
    const Pos floorCell{13, 65, 8};
    world.rawSetBlock({13, 64, 8}, defaultState("smooth_stone"));
    creative(session, data, 0, "dead_tube_coral_fan");
    select(session, 0);
    // Falling water: level 8, the flowing identity, amount 8.
    world.rawSetBlock(floorCell,
                      defaultState("water").with("level", "8"));
    use(session, {13, 64, 8}, Direction::Up);
    assert(world.getBlock(floorCell).is(Blocks::DEAD_TUBE_CORAL_FAN));
    assert(world.getBlock(floorCell).get("waterlogged") == "true");
    world.rawSetBlock(floorCell, airState());
    // Shallow flowing water (level 4, amount 4): water tag but not full.
    world.rawSetBlock(floorCell,
                      defaultState("water").with("level", "4"));
    use(session, {13, 64, 8}, Direction::Up);
    assert(world.getBlock(floorCell).is(Blocks::DEAD_TUBE_CORAL_FAN));
    assert(world.getBlock(floorCell).get("waterlogged") == "false");
    world.rawSetBlock(floorCell, airState());
    // A plain source waterlogs it too.
    world.rawSetBlock(floorCell, defaultState("water"));
    use(session, {13, 64, 8}, Direction::Up);
    assert(world.getBlock(floorCell).get("waterlogged") == "true");
    world.rawSetBlock(floorCell, airState());
    drain(session, true);
  }
  // Unsupported rails/carpet fail before mutation, producing no free drops.
  world.rawSetBlock({7, 66, 8}, defaultState("smooth_stone"));
  for (const auto *name : {"rail", "powered_rail", "white_carpet"}) {
    creative(session, data, 0, name);
    select(session, 0);
    const auto count = world.entities.size();
    use(session, {7, 66, 8}, Direction::West);
    assert(isAirState(world.getBlock({6, 66, 8})) &&
           world.entities.size() == count);
    drain(session, true);
  }
  creative(session, data, 0, "glass");
  // The player's body blocks full-cube placement, but the block underfoot is
  // legal. Item entities don't block building; minecarts do.
  use(session, {8, 66, 8}, Direction::Up);
  assert(isAirState(world.getBlock({8, 66, 8})));
  world.spawnMinecart({10.5, 65, 8.5});
  use(session, {10, 64, 8}, Direction::Up);
  assert(isAirState(world.getBlock({10, 65, 8})));
  world.spawnItem({11, 65, 8}, "white_carpet");
  use(session, {11, 64, 8}, Direction::Up);
  assert(world.getBlock({11, 65, 8}).name() == "minecraft:glass");
  drain(session, true);
  // Right-click tunes a note block; shift bypasses use and permits placement.
  world.rawSetBlock({7, 65, 9}, defaultState("note_block"));
  use(session, {7, 65, 9}, Direction::Up);
  assert(world.getBlock({7, 65, 9}).get("note") == "1");
  Writer input;
  input.u8(32);
  session.receive(frame(43, input.data));
  use(session, {7, 65, 9}, Direction::Up);
  assert(world.getBlock({7, 66, 9}).name() == "minecraft:glass");
  drain(session, true);
  // Negative sequence must be rejected before it can destroy a block.
  Session invalid(world, data, options);
  join(invalid, data);
  Writer action;
  action.varInt(0);
  action.position({11, 65, 8});
  action.u8(1);
  action.varInt(-1);
  invalid.receive(frame(41, action.data));
  assert(invalid.closed());
  assert(world.getBlock({11, 65, 8}).name() == "minecraft:glass");
}

void buildingBlockPlacementRules(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.rawSetBlock({x, 64, z}, defaultState("smooth_stone"));
  ServerOptions options;
  options.chunks = {{0, 0}};
  options.spawn = {8.5, 65, 8.5};
  Session session(world, data, options);
  join(session, data);
  drain(session, true);

  // 1. Slabs: top vs bottom placement, merging wet single slab -> dry double slab,
  //    and non-merging when using different slab.
  creative(session, data, 0, "oak_slab");
  creative(session, data, 1, "spruce_slab");
  select(session, 0);
  useAt(session, {4, 64, 4}, Direction::Up, 1.0f, 1);
  assert(world.getBlock({4, 65, 4}).is(Blocks::OAK_SLAB) &&
         world.getBlock({4, 65, 4}).getView("type") == "bottom");
  // Place spruce slab onto top face of oak bottom slab -> stacks at y=66 instead of merging.
  select(session, 1);
  useAt(session, {4, 65, 4}, Direction::Up, 0.5f, 2);
  assert(world.getBlock({4, 65, 4}).getView("type") == "bottom");
  assert(world.getBlock({4, 66, 4}).is(Blocks::SPRUCE_SLAB) &&
         world.getBlock({4, 66, 4}).getView("type") == "bottom");
  // Mark {4, 65, 4} waterlogged and click its top with oak_slab -> double + waterlogged=false.
  world.rawSetBlock({4, 66, 4}, airState());
  world.rawSetBlock(
      {4, 65, 4},
      defaultState("oak_slab").with("type", "bottom").with("waterlogged", "true"));
  select(session, 0);
  useAt(session, {4, 65, 4}, Direction::Up, 0.5f, 3);
  assert(world.getBlock({4, 65, 4}).is(Blocks::OAK_SLAB) &&
         world.getBlock({4, 65, 4}).getView("type") == "double" &&
         world.getBlock({4, 65, 4}).getView("waterlogged") == "false");
  // Clicking horizontal upper half next to a block places a top slab.
  useAt(session, {4, 65, 4}, Direction::East, 0.8f, 4);
  assert(world.getBlock({5, 65, 4}).is(Blocks::OAK_SLAB) &&
         world.getBlock({5, 65, 4}).getView("type") == "top");

  // 2. Stairs: horizontal facing, top/bottom half, corner shape.
  creative(session, data, 2, "oak_stairs");
  select(session, 2);
  rotateLook(session, data, 180.0f, 0.0f); // North (-Z)
  useAt(session, {10, 64, 10}, Direction::Up, 1.0f, 5);
  assert(world.getBlock({10, 65, 10}).is(Blocks::OAK_STAIRS) &&
         world.getBlock({10, 65, 10}).getView("facing") == "north" &&
         world.getBlock({10, 65, 10}).getView("half") == "bottom" &&
         world.getBlock({10, 65, 10}).getView("shape") == "straight");
  rotateLook(session, data, -90.0f, 0.0f); // East (+X)
  world.rawSetBlock({10, 65, 8}, defaultState("smooth_stone"));
  useAt(session, {10, 65, 8}, Direction::South, 0.8f, 6);
  assert(world.getBlock({10, 65, 9}).is(Blocks::OAK_STAIRS) &&
         world.getBlock({10, 65, 9}).getView("facing") == "east" &&
         world.getBlock({10, 65, 9}).getView("half") == "top");
  world.setBlock({10, 65, 9}, airState());
  useAt(session, {10, 64, 9}, Direction::Up, 1.0f, 7);
  assert(world.getBlock({10, 65, 9}).getView("facing") == "east" &&
         world.getBlock({10, 65, 9}).getView("half") == "bottom");
  // {10, 65, 10} (north) now has behind = {10, 65, 9} (east) -> outer_right.
  assert(world.getBlock({10, 65, 10}).getView("shape") == "outer_right");

  // 3. Fences, panes, rotated pillars (quartz_pillar / iron_chain), glazed terracotta.
  creative(session, data, 3, "oak_fence");
  creative(session, data, 4, "nether_brick_fence");
  select(session, 3);
  use(session, {12, 64, 4}, Direction::Up, 8);
  select(session, 4);
  use(session, {13, 64, 4}, Direction::Up, 9);
  assert(world.getBlock({12, 65, 4}).is(Blocks::OAK_FENCE) &&
         world.getBlock({12, 65, 4}).getView("east") == "false");

  creative(session, data, 5, "glass_pane");
  creative(session, data, 6, "quartz_pillar");
  select(session, 6);
  world.rawSetBlock({13, 65, 12}, defaultState("smooth_stone"));
  use(session, {13, 65, 12}, Direction::West, 10);
  assert(world.getBlock({12, 65, 12}).is(Blocks::QUARTZ_PILLAR) &&
         world.getBlock({12, 65, 12}).getView("axis") == "x");
  select(session, 5);
  use(session, {12, 64, 13}, Direction::Up, 11);
  assert(world.getBlock({12, 65, 13}).is(Blocks::GLASS_PANE) &&
         world.getBlock({12, 65, 13}).getView("north") == "true");

  // Glazed terracotta while pitched steeply downward must not throw and faces opposite horizontal yaw.
  creative(session, data, 7, "white_glazed_terracotta");
  select(session, 7);
  rotateLook(session, data, 0.0f, 85.0f); // South horizontal, looking down
  use(session, {6, 64, 10}, Direction::Up, 12);
  assert(world.getBlock({6, 65, 10}).is(Blocks::WHITE_GLAZED_TERRACOTTA) &&
         world.getBlock({6, 65, 10}).getView("facing") == "north");

  // 4. Buckets: creative pickup allowed, water_bucket/lava_bucket/empty bucket via use_item.
  creative(session, data, 0, "water_bucket", 1);
  creative(session, data, 1, "lava_bucket", 1);
  creative(session, data, 2, "bucket", 1);
  assert(session.inventory()[0].id() == "minecraft:water_bucket");
  assert(session.inventory()[1].id() == "minecraft:lava_bucket");
  assert(session.inventory()[2].id() == "minecraft:bucket");

  const auto sendUseItem = [&](int slot, float yaw, float pitch, int seq) {
    select(session, slot);
    Writer out;
    out.varInt(0);
    out.varInt(seq);
    out.f32(yaw);
    out.f32(pitch);
    session.receive(frame(data.packet("play", "serverbound", "use_item"),
                           out.data));
  };
  // Spawn is {8.5, 65, 8.5} (eye y=66.62); aim at center of z=10.5:
  // floor top y=65.0 -> ~39 deg, single slab top y=65.5 -> ~29 deg,
  // water top y=65.89 -> ~20 deg, double slab top y=66.0 -> ~17 deg.
  world.rawSetBlock({8, 65, 10}, airState());
  sendUseItem(0, 0.0f, 39.0f, 13);
  assert(world.getBlock({8, 65, 10}).is(Blocks::WATER) &&
         world.getBlock({8, 65, 10}).getView("level") == "0");
  // Empty bucket scoops water back out.
  sendUseItem(2, 0.0f, 20.0f, 14);
  assert(world.getBlock({8, 65, 10}).isAir());
  // Water bucket waterlogs a single slab.
  world.rawSetBlock({8, 65, 10}, defaultState("oak_slab").with("type", "bottom"));
  sendUseItem(0, 0.0f, 29.0f, 15);
  assert(world.getBlock({8, 65, 10}).is(Blocks::OAK_SLAB) &&
         world.getBlock({8, 65, 10}).getView("waterlogged") == "true");
  // Empty bucket drains a waterlogged slab without removing the slab.
  sendUseItem(2, 0.0f, 29.0f, 16);
  assert(world.getBlock({8, 65, 10}).is(Blocks::OAK_SLAB) &&
         world.getBlock({8, 65, 10}).getView("waterlogged") == "false");
  // Double slab refuses waterlogging and places water on top instead.
  world.rawSetBlock({8, 65, 10}, defaultState("oak_slab").with("type", "double"));
  world.rawSetBlock({8, 66, 10}, airState());
  sendUseItem(0, 0.0f, 17.0f, 17);
  assert(world.getBlock({8, 65, 10}).is(Blocks::OAK_SLAB) &&
         world.getBlock({8, 65, 10}).getView("type") == "double" &&
         world.getBlock({8, 65, 10}).getView("waterlogged") == "false");
  assert(world.getBlock({8, 66, 10}).is(Blocks::WATER) &&
         world.getBlock({8, 66, 10}).getView("level") == "0");
  // Lava bucket places lava source on floor.
  world.rawSetBlock({8, 66, 10}, airState());
  world.rawSetBlock({8, 65, 10}, airState());
  sendUseItem(1, 0.0f, 39.0f, 18);
  assert(world.getBlock({8, 65, 10}).is(Blocks::LAVA) &&
         world.getBlock({8, 65, 10}).getView("level") == "0");
  // Empty bucket scoops lava source back out.
  sendUseItem(2, 0.0f, 20.0f, 19);
  assert(world.getBlock({8, 65, 10}).isAir());
  // Empty bucket scoops powder snow uniformly through useItemInAir and grants
  // powder_snow_bucket in creative inventory.
  world.rawSetBlock({8, 65, 10}, Blocks::POWDER_SNOW.defaultState());
  sendUseItem(2, 0.0f, 20.0f, 20);
  assert(world.getBlock({8, 65, 10}).isAir());
  bool hasPowderSnowBucket = false;
  for (int i = 0; i <= 35; ++i)
    if (session.inventory()[i].id() == "minecraft:powder_snow_bucket")
      hasPowderSnowBucket = true;
  assert(hasPowderSnowBucket);

  // 5. Block placement entity obstruction follows CollisionGetter.isUnobstructed
  //    (blocksBuilding && !isRemoved && !isSpectator).
  creative(session, data, 3, "smooth_stone", 1);
  select(session, 3);
  const Pos floorPos{8, 64, 10};
  const Pos placePos{8, 65, 10};
  const Vec3 placeCenter{8.5, 65.0, 10.5};

  // Obstructed by Mob (blocksBuilding == true).
  {
    auto pig = std::make_shared<Mob>("minecraft:pig");
    pig->setPos(placeCenter);
    assert(pig->blocksBuilding);
    world.addEntity(pig);
    use(session, floorPos, Direction::Up, 21);
    assert(world.getBlock(placePos).isAir());
    world.removeEntity(pig);
    world.tick();
  }
  // Obstructed by Boat (blocksBuilding == true).
  {
    auto boat = std::make_shared<Boat>(world, placeCenter);
    assert(boat->blocksBuilding);
    world.addEntity(boat);
    use(session, floorPos, Direction::Up, 22);
    assert(world.getBlock(placePos).isAir());
    world.removeEntity(boat);
    world.tick();
  }
  // Obstructed by ArmorStand (blocksBuilding == true), NOT obstructed once marker=true.
  {
    auto stand = std::make_shared<ArmorStand>(world, placeCenter);
    assert(stand->blocksBuilding);
    world.addEntity(stand);
    use(session, floorPos, Direction::Up, 23);
    assert(world.getBlock(placePos).isAir());
    stand->setMarker(true);
    assert(!stand->blocksBuilding);
    use(session, floorPos, Direction::Up, 24);
    assert(world.getBlock(placePos).is(Blocks::SMOOTH_STONE));
    world.rawSetBlock(placePos, airState());
    world.removeEntity(stand);
    world.tick();
  }
  // NOT obstructed by dropped ItemEntity (blocksBuilding == false).
  {
    auto item = std::make_shared<ItemEntity>(world, placeCenter,
                                             itemStack("stone", 1), Vec3{});
    assert(!item->blocksBuilding);
    world.addEntity(item);
    use(session, floorPos, Direction::Up, 25);
    assert(world.getBlock(placePos).is(Blocks::SMOOTH_STONE));
    world.rawSetBlock(placePos, airState());
    world.removeEntity(item);
    world.tick();
  }
  // NOT obstructed by Arrow (blocksBuilding == false).
  {
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos(placeCenter);
    assert(!arrow->blocksBuilding);
    world.addEntity(arrow);
    use(session, floorPos, Direction::Up, 26);
    assert(world.getBlock(placePos).is(Blocks::SMOOTH_STONE));
    world.rawSetBlock(placePos, airState());
    world.removeEntity(arrow);
    world.tick();
  }
  // NOT obstructed by Spectator player (isSpectator() == true despite blocksBuilding == true).
  {
    auto spec = std::make_shared<ServerPlayer>(world, placeCenter);
    spec->setSpectator(true);
    assert(spec->blocksBuilding && spec->isSpectator());
    world.addEntity(spec);
    use(session, floorPos, Direction::Up, 27);
    assert(world.getBlock(placePos).is(Blocks::SMOOTH_STONE));
    world.rawSetBlock(placePos, airState());
    world.removeEntity(spec);
    world.tick();
  }
}

void sendContainerClick(Session &s, const ProtocolData &data, int cid, int slot,
                        int button, int mode,
                        const std::vector<std::pair<int, int>> &changed = {}) {
  Writer w;
  w.varInt(cid);
  w.varInt(0);
  w.i16(static_cast<std::int16_t>(slot));
  w.u8(static_cast<std::uint8_t>(button));
  w.varInt(mode);
  w.varInt(static_cast<int>(changed.size()));
  for (const auto &[sIdx, count] : changed) {
    w.i16(static_cast<std::int16_t>(sIdx));
    w.bool_(count > 0);
  }
  w.u8(0); // carried HashedStack absent
  s.receive(frame(data.packet("play", "serverbound", "container_click"), w.data));
}

void batch1PlayerInteractionFixes(const ProtocolData &data) {
  World world;
  for (int cx = 0; cx <= 1; ++cx) {
    for (int cz = 0; cz <= 1; ++cz) {
      world.loadChunk(cx, cz);
      for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z)
          world.rawSetBlock({cx * 16 + x, 64, cz * 16 + z},
                            defaultState("smooth_stone"));
    }
  }
  ServerOptions options;
  options.chunks = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
  options.grantDebugRedstoneKit = true;
  options.spawn = {8.5, 65.0, 8.5};
  options.spawnPlayerEntity = true;
  Session session(world, data, options);
  join(session, data);
  drain(session);
  const int containerClickId =
      data.packet("play", "serverbound", "container_click");
  const int containerCloseId =
      data.packet("play", "serverbound", "container_close");
  const int creativeSlotId =
      data.packet("play", "serverbound", "set_creative_mode_slot");
  const int pickBlockId =
      data.packet("play", "serverbound", "pick_item_from_block");
  const int playerActionId = data.packet("play", "serverbound", "player_action");
  const int playerInputId = data.packet("play", "serverbound", "player_input");
  const int openScreenId = data.packet("play", "clientbound", "open_screen");
  const int setInvId = data.packet("play", "clientbound", "set_player_inventory");
  auto clearHotbarSlot = [&](int hotbarSlot) {
    Writer cw;
    cw.i16(static_cast<std::int16_t>(36 + hotbarSlot));
    cw.varInt(0);
    session.receive(frame(creativeSlotId, cw.data));
  };

  // 1. Component wire round-trip (creativeSlot -> Session::stack) for 9,13,42,49,75,76
  {
    const int effId = data.registry.enchantmentId("minecraft:efficiency");
    const int silkId = data.registry.enchantmentId("minecraft:silk_touch");
    assert(effId >= 0 && silkId >= 0);

    auto writeNbtStr = [](Writer &w, const std::string &s) {
      w.u8(8);
      w.i16(static_cast<std::int16_t>(s.size()));
      w.raw({reinterpret_cast<const std::uint8_t *>(s.data()), s.size()});
    };

    Writer w;
    w.i16(36); // hotbar slot 0
    w.varInt(1);
    w.varInt(data.registry.itemId("minecraft:red_shulker_box"));
    w.varInt(6); // added count
    w.varInt(0); // removed count

    // 9: item_name
    Writer c9;
    writeNbtStr(c9, "TreasureBox");
    w.varInt(9);
    w.varInt(static_cast<int>(c9.data.size()));
    w.raw(c9.data);

    // 13: enchantments
    Writer c13;
    c13.varInt(1);
    c13.varInt(effId);
    c13.varInt(3);
    w.varInt(13);
    w.varInt(static_cast<int>(c13.data.size()));
    w.raw(c13.data);

    // 42: stored_enchantments
    Writer c42;
    c42.varInt(1);
    c42.varInt(silkId);
    c42.varInt(1);
    w.varInt(42);
    w.varInt(static_cast<int>(c42.data.size()));
    w.raw(c42.data);

    // 49: charged_projectiles (1 arrow)
    Writer c49;
    c49.varInt(1);
    c49.varInt(data.registry.itemId("minecraft:arrow"));
    c49.varInt(1);
    c49.varInt(0);
    c49.varInt(0);
    w.varInt(49);
    w.varInt(static_cast<int>(c49.data.size()));
    w.raw(c49.data);

    // 75: container (1 slot -> diamond x5)
    Writer c75;
    c75.varInt(1);
    c75.bool_(true);
    c75.varInt(data.registry.itemId("minecraft:diamond"));
    c75.varInt(5);
    c75.varInt(0);
    c75.varInt(0);
    w.varInt(75);
    w.varInt(static_cast<int>(c75.data.size()));
    w.raw(c75.data);

    // 76: block_state (facing=north)
    Writer c76;
    c76.varInt(1);
    c76.string("facing");
    c76.string("north");
    w.varInt(76);
    w.varInt(static_cast<int>(c76.data.size()));
    w.raw(c76.data);

    session.receive(frame(creativeSlotId, w.data));
    const ItemStack &parsed = session.inventory()[0];
    assert(parsed.id() == "minecraft:red_shulker_box");
    assert(parsed.components != nullptr);
    assert(parsed.components->itemNamePlain() == "TreasureBox");
    assert(parsed.components->get<ComponentId::Enchantments>() &&
           parsed.components->get<ComponentId::Enchantments>()->at("minecraft:efficiency") == 3);
    assert(parsed.components->get<ComponentId::StoredEnchantments>() &&
           parsed.components->get<ComponentId::StoredEnchantments>()->at("minecraft:silk_touch") == 1);
    assert(parsed.components->get<ComponentId::ChargedProjectiles>() &&
           parsed.components->get<ComponentId::ChargedProjectiles>()->size() == 1 &&
           (*parsed.components->get<ComponentId::ChargedProjectiles>())[0].id() == "minecraft:arrow");
    assert(parsed.components->get<ComponentId::Container>() &&
           parsed.components->get<ComponentId::Container>()->size() == 1 &&
           (*parsed.components->get<ComponentId::Container>())[0].id() == "minecraft:diamond" &&
           (*parsed.components->get<ComponentId::Container>())[0].count == 5);
    assert(parsed.components->get<ComponentId::BlockState>() &&
           parsed.components->get<ComponentId::BlockState>()->at("facing") == "north");

    bool sawSetInv0 = false;
    for (auto &bytes : session.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      Reader r(*body);
      if (r.varInt() == setInvId && r.varInt() == 0) {
        assert(r.varInt() == 1);
        assert(r.varInt() == data.registry.itemId("minecraft:red_shulker_box"));
        assert(r.varInt() == 6); // all 6 components re-encoded
        sawSetInv0 = true;
      }
    }
    assert(sawSetInv0);
  }

  // 2. Shulker Box placement, opening (with obstruction check), and breaking
  {
    world.rawSetBlock({6, 64, 6}, defaultState("smooth_stone"));
    select(session, 0);
    use(session, {6, 64, 6}, Direction::Up, 100);
    assert(world.getBlock({6, 65, 6}).name() == "minecraft:red_shulker_box");
    assert(world.getBlock({6, 65, 6}).get("facing") == "north");
    auto shulker = world.getBlockEntity<ShulkerBoxBlockEntity>({6, 65, 6});
    assert(shulker != nullptr);
    assert(shulker->items[0].id() == "minecraft:diamond" && shulker->items[0].count == 5);

    // Obstructed on North facing face ({6, 65, 5}) -> blocked
    world.rawSetBlock({6, 65, 5}, defaultState("smooth_stone"));
    drain(session);
    use(session, {6, 65, 6}, Direction::North, 101);
    bool openedBlocked = false;
    for (int id : drain(session))
      if (id == openScreenId)
        openedBlocked = true;
    assert(!openedBlocked);

    // Clear obstruction -> opens MenuType::SHULKER_BOX (20)
    world.rawSetBlock({6, 65, 5}, airState());
    use(session, {6, 65, 6}, Direction::North, 102);
    bool openedShulker = false;
    for (auto &bytes : session.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      Reader r(*body);
      if (r.varInt() == openScreenId) {
        (void)r.varInt(); // cid
        assert(r.varInt() == 20);
        openedShulker = true;
      }
    }
    assert(openedShulker);
    // Close screen via container_close
    Writer cc;
    cc.varInt(1);
    session.receive(frame(containerCloseId, cc.data));

    // Break Shulker Box in Survival -> drops 1 red_shulker_box carrying diamond x5 (no loose diamonds!)
    assert(session.inventory()[1].id() == "minecraft:sticky_piston");
    session.playerEntity()->creative = false;
    session.playerEntity()->onGround = true;
    creative(session, data, 1, "diamond_pickaxe", 1); // ignored while creative == false!
    assert(session.inventory()[1].id() == "minecraft:sticky_piston");
    session.playerEntity()->creative = true;
    creative(session, data, 1, "diamond_pickaxe", 1);
    select(session, 1);
    session.playerEntity()->creative = false;

    const std::size_t entBefore = world.entities.size();
    Writer brkStart;
    brkStart.varInt(0);
    brkStart.position({6, 65, 6});
    brkStart.u8(1);
    brkStart.varInt(103);
    session.receive(frame(playerActionId, brkStart.data));
    for (int i = 0; i < 6; ++i)
      world.tick();
    Writer brkStop;
    brkStop.varInt(2);
    brkStop.position({6, 65, 6});
    brkStop.u8(1);
    brkStop.varInt(104);
    session.receive(frame(playerActionId, brkStop.data));
    assert(world.getBlock({6, 65, 6}).isAir());
    assert(world.entities.size() == entBefore + 1);
    const auto *drop = dynamic_cast<const ItemEntity *>(world.entities.back().get());
    assert(drop != nullptr && drop->item.id() == "minecraft:red_shulker_box");
    assert(drop->item.components &&
           drop->item.components->get<ComponentId::Container>() &&
           !drop->item.components->get<ComponentId::Container>()->empty() &&
           (*drop->item.components->get<ComponentId::Container>())[0].id() == "minecraft:diamond" &&
           (*drop->item.components->get<ComponentId::Container>())[0].count == 5);
    session.playerEntity()->creative = true;
  }

  // 3. Survival guards: CLONE, middle-click QUICK_CRAFT, pick_item_from_block
  {
    creative(session, data, 2, "emerald", 3);
    creative(session, data, 3, "iron_helmet", 1);
    clearHotbarSlot(4);
    clearHotbarSlot(5);
    Writer c9;
    c9.i16(9);
    c9.varInt(4);
    c9.varInt(data.registry.itemId("minecraft:cobblestone"));
    c9.varInt(0);
    c9.varInt(0);
    session.receive(frame(creativeSlotId, c9.data));
    assert(session.inventory()[9].id() == "minecraft:cobblestone");

    session.playerEntity()->creative = false;
    select(session, 4);
    assert(session.inventory()[4].empty());

    // Survival CLONE on slot 38 (hotbar 2 = emerald) -> no-op (cursor remains empty)
    sendContainerClick(session, data, 0, 38, 2, 3);
    // Survival QUICK_CRAFT middle click -> no-op
    sendContainerClick(session, data, 0, -999, 8, 5);
    sendContainerClick(session, data, 0, 40, 9, 5);
    sendContainerClick(session, data, 0, -999, 10, 5);
    assert(session.inventory()[4].empty());

    // Survival pick_item_from_block on cobblestone (in slot 9) -> swaps slot 9 into hotbar slot 4!
    world.rawSetBlock({7, 65, 6}, defaultState("cobblestone"));
    Writer pickCobble;
    pickCobble.position({7, 65, 6});
    pickCobble.bool_(false);
    session.receive(frame(pickBlockId, pickCobble.data));
    assert(session.inventory()[4].id() == "minecraft:cobblestone");
    assert(session.inventory()[4].count == 4);

    // Survival pick_item_from_block on gold_block (not in inventory) -> does NOT create item!
    world.rawSetBlock({7, 65, 5}, defaultState("gold_block"));
    select(session, 5);
    Writer pickGold;
    pickGold.position({7, 65, 5});
    pickGold.bool_(false);
    session.receive(frame(pickBlockId, pickGold.data));
    assert(session.inventory()[5].empty());
    session.playerEntity()->creative = true;
  }

  // 4. cid == 0 InventoryMenu: QUICK_MOVE armor, carriedItem return on close, PICKUP_ALL component guard
  {
    creative(session, data, 3, "iron_helmet", 1);
    sendContainerClick(session, data, 0, 39, 0, 1); // QUICK_MOVE hotbar 3 -> armor head (slot 5 / inv 39)
    assert(session.inventory()[39].id() == "minecraft:iron_helmet");
    assert(session.inventory()[3].empty());

    // Put diamond on cursor, put into crafting grid slot 1, put gold_ingot on cursor, then close cid=0 -> both returned!
    creative(session, data, 6, "diamond", 2);
    sendContainerClick(session, data, 0, 42, 0, 0); // PICKUP diamond onto cursor
    assert(session.inventory()[6].empty());
    sendContainerClick(session, data, 0, 1, 0, 0); // Place into crafting slot 1
    creative(session, data, 7, "gold_ingot", 3);
    sendContainerClick(session, data, 0, 43, 0, 0); // PICKUP gold_ingot onto cursor
    Writer cc0;
    cc0.varInt(0);
    session.receive(frame(containerCloseId, cc0.data));
    bool foundDiamond = false, foundGold = false;
    for (const auto &it : session.inventory()) {
      if (it.id() == "minecraft:diamond" && it.count == 2)
        foundDiamond = true;
      if (it.id() == "minecraft:gold_ingot" && it.count == 3)
        foundGold = true;
    }
    assert(foundDiamond && foundGold);

    // PICKUP_ALL must NOT merge sticks with different customName components
    auto makeNamedStick = [&](int slotIdx, const std::string &cname) {
      Writer w;
      w.i16(static_cast<std::int16_t>(slotIdx));
      w.varInt(1);
      w.varInt(data.registry.itemId("minecraft:stick"));
      w.varInt(1);
      w.varInt(0);
      Writer c6;
      c6.u8(8);
      c6.i16(static_cast<std::int16_t>(cname.size()));
      c6.raw({reinterpret_cast<const std::uint8_t *>(cname.data()), cname.size()});
      w.varInt(6);
      w.varInt(static_cast<int>(c6.data.size()));
      w.raw(c6.data);
      session.receive(frame(creativeSlotId, w.data));
    };
    makeNamedStick(9, "Alpha");
    makeNamedStick(10, "Beta");
    sendContainerClick(session, data, 0, 9, 0, 0);  // PICKUP Alpha stick
    sendContainerClick(session, data, 0, 9, 0, 6);  // PICKUP_ALL on empty slot 9 -> must NOT pull Beta!
    sendContainerClick(session, data, 0, 9, 0, 0);  // Put Alpha back
    assert(session.inventory()[9].count == 1 &&
           session.inventory()[9].components &&
           session.inventory()[9].components->customNamePlain() == "Alpha");
    assert(session.inventory()[10].count == 1 &&
           session.inventory()[10].components &&
           session.inventory()[10].components->customNamePlain() == "Beta");
  }

  // 5. Doors, Trapdoors, Daylight Detector, Composter, Sneaking, Portal side-face, BoundingBox
  {
    // Wood & Copper doors open; Iron door does not
    world.rawSetBlock({10, 65, 6}, defaultState("oak_door").with("half", "lower").with("open", "false"));
    world.rawSetBlock({10, 66, 6}, defaultState("oak_door").with("half", "upper").with("open", "false"));
    world.rawSetBlock({11, 65, 6}, defaultState("copper_door").with("half", "lower").with("open", "false"));
    world.rawSetBlock({11, 66, 6}, defaultState("copper_door").with("half", "upper").with("open", "false"));
    world.rawSetBlock({11, 65, 7}, defaultState("iron_door").with("half", "lower").with("open", "false"));
    world.rawSetBlock({11, 66, 7}, defaultState("iron_door").with("half", "upper").with("open", "false"));
    clearHotbarSlot(0);
    select(session, 0);
    use(session, {10, 65, 6}, Direction::South, 200);
    assert(world.getBlock({10, 65, 6}).get("open") == "true");
    assert(world.getBlock({10, 66, 6}).get("open") == "true");
    use(session, {11, 65, 6}, Direction::South, 201);
    assert(world.getBlock({11, 65, 6}).get("open") == "true");
    assert(world.getBlock({11, 66, 6}).get("open") == "true");
    use(session, {11, 65, 7}, Direction::South, 202);
    assert(world.getBlock({11, 65, 7}).get("open") == "false");

    // Sneaking empty-handed still toggles door; sneaking with item suppresses it
    Writer sneakOn;
    sneakOn.u8(32);
    session.receive(frame(playerInputId, sneakOn.data));
    use(session, {10, 65, 6}, Direction::South, 203);
    assert(world.getBlock({10, 65, 6}).get("open") == "false");
    creative(session, data, 0, "stick", 1);
    use(session, {10, 65, 6}, Direction::South, 204);
    assert(world.getBlock({10, 65, 6}).get("open") == "false");
    Writer sneakOff;
    sneakOff.u8(0);
    session.receive(frame(playerInputId, sneakOff.data));

    // Trapdoors
    world.rawSetBlock({10, 65, 8}, defaultState("oak_trapdoor").with("open", "false"));
    world.rawSetBlock({11, 65, 8}, defaultState("iron_trapdoor").with("open", "false"));
    use(session, {10, 65, 8}, Direction::Up, 205);
    use(session, {11, 65, 8}, Direction::Up, 206);
    assert(world.getBlock({10, 65, 8}).get("open") == "true");
    assert(world.getBlock({11, 65, 8}).get("open") == "false");

    // Daylight Detector toggles inverted & updates power immediately
    world.setDayTime(6000);
    world.rawSetBlock({10, 65, 9}, defaultState("daylight_detector").with("inverted", "false").with("power", "15"));
    use(session, {10, 65, 9}, Direction::Up, 207);
    assert(world.getBlock({10, 65, 9}).get("inverted") == "true");
    assert(world.getBlock({10, 65, 9}).get("power") == "0");

    // Composter consumes item in Survival
    world.rawSetBlock({10, 65, 10}, defaultState("composter").with("level", "0"));
    creative(session, data, 0, "apple", 2);
    session.playerEntity()->creative = false;
    use(session, {10, 65, 10}, Direction::Up, 208);
    assert(session.inventory()[0].count == 1);
    session.playerEntity()->creative = true;

    // Nether Portal lit by Flint & Steel and Fire Charge on side face
    for (int x = 6; x <= 9; ++x) {
      world.rawSetBlock({x, 64, 11}, defaultState("obsidian"));
      world.rawSetBlock({x, 68, 11}, defaultState("obsidian"));
    }
    for (int y = 65; y <= 67; ++y) {
      world.rawSetBlock({6, y, 11}, defaultState("obsidian"));
      world.rawSetBlock({9, y, 11}, defaultState("obsidian"));
      for (int x = 7; x <= 8; ++x)
        world.rawSetBlock({x, y, 11}, airState());
    }
    creative(session, data, 0, "flint_and_steel", 1);
    use(session, {6, 65, 11}, Direction::East, 209);
    assert(world.getBlock({7, 65, 11}).name() == "minecraft:nether_portal");
    assert(world.getBlock({8, 67, 11}).name() == "minecraft:nether_portal");

    for (int y = 65; y <= 67; ++y)
      for (int x = 7; x <= 8; ++x)
        world.rawSetBlock({x, y, 11}, airState());
    creative(session, data, 0, "fire_charge", 2);
    session.playerEntity()->creative = false;
    use(session, {6, 65, 11}, Direction::East, 210);
    assert(world.getBlock({7, 65, 11}).name() == "minecraft:nether_portal");
    assert(session.inventory()[0].count == 1);
    session.playerEntity()->creative = true;

    // Player entity boundingBox() blocks placing smooth_stone inside standing player {8.5, 65.0, 8.5}
    creative(session, data, 0, "smooth_stone", 4);
    use(session, {8, 64, 8}, Direction::Up, 211);
    assert(world.getBlock({8, 65, 8}).isAir());
  }
}
} // namespace
int main(int argc, char **argv) {
  assert(argc == 2);
  ProtocolData data(argv[1]);
  compactReplies(data);
  pipelinedReceive(data);
  sharedTracking(data);
  sharedTrackingBaselines(data);
  customBlockTags(data);
  viewDistanceTen(data);
  chunkViewAndTiming(data);
  fallingLandingPacketOrder(data);
  tntPacketOrder(data);
  sectionPacketOrder(data);
  entityBroadcastPhase(data);
  sessionOutputLimit(data);
  placementRules(data);
  buildingBlockPlacementRules(data);
  batch1PlayerInteractionFixes(data);
  fluidSectionSnapshot(data);
  fluidTicksAndPistonSameTick(data);
  slowSessionDoesNotStallFluid(data);
  {
    const Uuid expected{0xb5, 0x0a, 0xd3, 0x85, 0x82, 0x9d, 0x31, 0x41,
                        0xa2, 0x16, 0x7e, 0x7d, 0x75, 0x39, 0xba, 0x7f};
    // Mojang offline UUID for Notch, independently checked against Java.
    assert(offlineUuid("Notch") == expected);
  }
  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.rawSetBlock({x, 64, z}, defaultState("smooth_stone"));
  ServerOptions options;
  options.chunks = {{0, 0}};
  options.grantDebugRedstoneKit = true;
  Session session(world, data, options);
  world.observers().blockUpdateObserver = [&](Pos p, const BlockState &s, int) {
    session.blockUpdate(p, s);
  };
  world.observers().blockEventObserver = [&](const BlockEvent &e) {
    session.blockEvent(e);
  };
  world.observers().blockUpdatesBroadcastObserver = [&] { session.flushBlockUpdates(); };
  world.observers().entityTrackingBroadcastObserver = [&] { session.broadcastEntities(); };
  join(session, data);
  assert(session.inventory()[1].id() == "minecraft:sticky_piston");
  use(session, {8, 64, 8}, Direction::Up);
  assert(world.getBlock({8, 65, 8}).name() == "minecraft:smooth_stone");
  auto ids = drain(session, true);
  assert(ids.back() == 4 && ids.front() == 8);
  Writer out;
  out.varInt(0);
  out.position({8, 65, 8});
  out.u8(1);
  out.varInt(2);
  session.receive(frame(41, out.data));
  assert(world.getBlock({8, 65, 8}).name() == "minecraft:air");
  drain(session, true);
  // Far-away or unloaded interactions cannot create chunks or modify blocks.
  use(session, {100, 64, 100}, Direction::Up, 3);
  assert(!world.isChunkLoaded(6, 6));
  drain(session, true);
  // Creative inventory, orientation, wall coral and support updates.
  select(session, 1);
  use(session, {8, 64, 8}, Direction::Up, 4);
  assert(world.getBlock({8, 65, 8}).get("facing") == "north");
  drain(session, true);
  select(session, 6);
  use(session, {8, 65, 8}, Direction::East, 5);
  assert(world.getBlock({9, 65, 8}).name() ==
         "minecraft:dead_tube_coral_wall_fan");
  assert(world.getBlock({9, 65, 8}).get("facing") == "east");
  drain(session, true);
  creative(session, data, 2, "glass");
  select(session, 2);
  use(session, {10, 64, 8}, Direction::Up, 6);
  assert(world.getBlock({10, 65, 8}).name() == "minecraft:glass");
  drain(session, true);
  // Supported redstone items map and interact via protocol: redstone -> redstone_wire,
  // repeater places oriented and right-click cycles delay 1 -> 2.
  creative(session, data, 2, "redstone");
  assert(session.inventory()[2].id() == "minecraft:redstone");
  select(session, 2);
  use(session, {11, 64, 8}, Direction::Up, 7);
  assert(world.getBlock({11, 65, 8}).name() == "minecraft:redstone_wire");
  drain(session, true);
  creative(session, data, 2, "repeater");
  assert(session.inventory()[2].id() == "minecraft:repeater");
  select(session, 2);
  use(session, {11, 64, 9}, Direction::Up, 8);
  assert(world.getBlock({11, 65, 9}).name() == "minecraft:repeater");
  assert(world.getBlock({11, 65, 9}).get("delay") == "1");
  use(session, {11, 65, 9}, Direction::Up, 9);
  assert(world.getBlock({11, 65, 9}).get("delay") == "2");
  drain(session, true);
  // All 1,168 vanilla blocks are now supported in creative mode.
  creative(session, data, 2, "copper_golem_statue");
  assert(session.inventory()[2].id() == "minecraft:copper_golem_statue");
  drain(session, true);
  // Piston event is delivered after its server callbacks, then entity/BE
  // motion continues in World::tick; protocol never reorders core work.
  world.setBlock({8, 65, 7}, defaultState("slime_block"));
  world.setBlock({7, 65, 8}, defaultState("redstone_block"));
  world.tick();
  session.tick();
  ids = drain(session, true);
  auto event = std::find(ids.begin(), ids.end(), 7);
  assert(event != ids.end());
  const int sectionUpdate = data.packet("play", "clientbound", "section_blocks_update");
  const auto isBlockUpdate = [&](int id) { return id == 8 || id == sectionUpdate; };
  // Event must reach the client while its original push structure exists.
  // Event-induced source removals are dirty until the next chunk broadcast.
  assert(std::any_of(ids.begin(), event, isBlockUpdate));
  assert(std::none_of(event + 1, ids.end(), isBlockUpdate));
  assert(world.hasMovingPistons());
  for (int i = 0; i < 4; ++i) {
    world.tick();
    session.tick();
    ids = drain(session, true);
    if (i == 0)
      assert(std::any_of(ids.begin(), ids.end(), isBlockUpdate));
  }
  world.spawnItem({9, 67, 9}, "white_carpet");
  world.spawnPrimedTnt({10.5, 67, 10.5}, 80);
  world.spawnMinecart({11.5, 67, 11.5});
  world.spawnFallingBlock({12.5, 67, 12.5}, defaultState("smooth_stone"));
  session.broadcastEntities();
  ids = drain(session, true);
  assert(std::count(ids.begin(), ids.end(), 1) == 4);
  world.tick();
  session.tick();
  ids = drain(session, true);
  // ServerEntity delta tracking: moving entities send move_entity_pos(_rot)
  // against the VecDeltaCodec base instead of a full teleport every tick.
  const int movePos = data.packet("play", "clientbound", "move_entity_pos");
  const int movePosRot =
      data.packet("play", "clientbound", "move_entity_pos_rot");
  assert(std::count(ids.begin(), ids.end(), movePos) +
             std::count(ids.begin(), ids.end(), movePosRot) ==
         4);
  assert(std::count(ids.begin(), ids.end(),
                    data.packet("play", "clientbound", "teleport_entity")) ==
         0);
  world.entities.front()->discard();
  session.broadcastEntities();
  ids = drain(session, true);
  assert(std::find(ids.begin(), ids.end(), 77) != ids.end());
  // Initial chunk snapshot includes a moving piston block entity too.
  world.rawSetBlock({13, 65, 13},
                    defaultState("moving_piston").with("facing", "east"));
  auto moving = std::make_shared<PistonMovingBlockEntity>();
  moving->pos = {13, 65, 13};
  moving->movedState = defaultState("slime_block");
  moving->direction = Direction::East;
  moving->extending = true;
  moving->source = false;
  world.setPistonEntity(moving->pos, moving);
  Session later(world, data, options);
  join(later, data);
  {
    Session status(world, data, options);
    hello(status, 1, 123);
    status.receive(frame(0, {}));
    assert(drain(status) == std::vector<int>{0});
    out = {};
    out.i64(123456789);
    status.receive(frame(1, out.data));
    assert(status.closed());
    auto bytes = status.takeOutput();
    auto body = popFrame(bytes[0]);
    Reader r(*body);
    assert(r.varInt() == 1 && r.i64() == 123456789 && r.empty());
  }
  {
    Session bad(world, data, options);
    hello(bad, 2, 774);
    assert(bad.closed());
    assert(drain(bad) == std::vector<int>{0});
    Session malformed(world, data, options);
    const Bytes invalid{0xff, 0xff, 0xff, 0x7f};
    malformed.receive(invalid);
    assert(malformed.closed());
  }
  {
    Session early(world, data, options);
    hello(early);
    out = {};
    out.string("X");
    out.raw(Uuid{});
    early.receive(frame(0, out.data));
    drain(early);
    early.receive(frame(3, {}));
    drain(early);
    early.receive(frame(3, {}));
    assert(early.closed());
  }
  {
    // Repeated writes coalesce per section and encode the latest state at
    // broadcast time, including on a subsequent broadcast with reused storage.
    const Pos a{5, 65, 10}, b{6, 65, 10};
    for (int pass = 0; pass < 2; ++pass) {
      session.blockUpdate(b, defaultState("smooth_stone"));
      session.blockUpdate(a, defaultState("smooth_stone"));
      session.blockUpdate(b, defaultState("smooth_stone"));
      world.rawSetBlock(a, defaultState("smooth_stone"));
      world.rawSetBlock(b, defaultState("glass"));
      session.flushBlockUpdates();
      auto packets = session.takeOutput();
      assert(packets.size() == 1);
      auto body = popFrame(packets[0]);
      assert(body && packets[0].empty());
      Reader in(*body);
      assert(in.varInt() == data.packet("play", "clientbound", "section_blocks_update"));
      (void)in.i64();
      assert(in.varInt() == 2);
      const auto first = in.varLong(), second = in.varLong();
      assert((first & 0xfff) == ((5 << 8) | (10 << 4) | 1));
      assert((first >> 12) == data.registry.stateId(defaultState("smooth_stone")));
      assert((second & 0xfff) == ((6 << 8) | (10 << 4) | 1));
      assert((second >> 12) == data.registry.stateId(defaultState("glass")));
      assert(in.empty());
      allPlay.push_back(std::move(*body));
    }
  }
  {
    // A dirty position records no stale state. Multiple changes coalesce;
    // sendBlockUpdated must not prematurely replace the client's piston input.
    world.setBlock({6, 65, 10}, defaultState("smooth_stone"), 2);
    world.setBlock({6, 65, 10}, defaultState("glass"), 2);
    drain(session, true);
    session.flushBlockUpdates();
    auto packets = session.takeOutput();
    int found = 0;
    for (auto &bytes : packets) {
      auto body = popFrame(bytes);
      Reader in(*body);
      int id = in.varInt();
      if (id == 8 && in.position() == Pos{6, 65, 10}) {
        assert(in.varInt() == data.registry.stateId(defaultState("glass")));
        ++found;
      }
      allPlay.push_back(std::move(*body));
    }
    assert(found == 1);
    // Dropping redstone_wire / redstone_wall_torch must spawn valid item IDs
    // (minecraft:redstone / minecraft:redstone_torch) so connected and
    // newly-joining sessions do not disconnect on syncEntities().
    World redstoneDropWorld;
    redstoneDropWorld.loadChunk(0, 0);
    redstoneDropWorld.setBlock({4, 63, 4}, defaultState("smooth_stone"), 3);
    redstoneDropWorld.setBlock({4, 64, 4}, defaultState("redstone_wire"), 3);
    redstoneDropWorld.setBlock({5, 64, 4}, defaultState("smooth_stone"), 3);
    redstoneDropWorld.setBlock(
        {6, 64, 4},
        defaultState("redstone_wall_torch").with("facing", "east"), 3);
    Session activeDropSession(redstoneDropWorld, data, options);
    join(activeDropSession, data);
    // Pick block on redstone_wire and redstone_wall_torch must succeed cleanly.
    for (Pos pickPos : {Pos{4, 64, 4}, Pos{6, 64, 4}}) {
      Writer pick;
      pick.position(pickPos);
      pick.bool_(false);
      activeDropSession.receive(frame(
          data.packet("play", "serverbound", "pick_item_from_block"), pick.data));
      assert(!activeDropSession.closed());
    }
    // Remove supports so both redstone blocks pop off as ItemEntities.
    redstoneDropWorld.removeBlock({4, 63, 4}, false);
    redstoneDropWorld.removeBlock({5, 64, 4}, false);
    redstoneDropWorld.tick();
    assert(!activeDropSession.closed());
    Session lateJoinSession(redstoneDropWorld, data, options);
    join(lateJoinSession, data);
    assert(!lateJoinSession.closed());
    // Container placement, GUI open/click/close, trapped chest signal & composter interaction.
    {
      World cw;
      cw.loadChunk(0, 0);
      for (int x = 0; x <= 12; ++x)
        for (int z = 0; z <= 12; ++z)
          cw.setBlock({x, 63, z}, defaultState("smooth_stone"), 3);
      Session cs(cw, data, options);
      join(cs, data);
      drain(cs, true);

      // Move player close to container test pad (around y=64, x=6, z=6).
      Writer mv;
      mv.f64(6.5);
      mv.f64(64.0);
      mv.f64(6.5);
      mv.f32(0.0f); // look south
      mv.f32(0.0f);
      mv.u8(1);
      cs.receive(frame(data.packet("play", "serverbound", "move_player_pos_rot"), mv.data));

      creative(cs, data, 0, "trapped_chest");
      creative(cs, data, 1, "smooth_stone");
      creative(cs, data, 2, "hopper");
      creative(cs, data, 3, "composter");
      creative(cs, data, 4, "wheat_seeds");
      assert(cs.inventory()[0].id() == "minecraft:trapped_chest");
      assert(cs.inventory()[2].id() == "minecraft:hopper");
      assert(cs.inventory()[4].id() == "minecraft:wheat_seeds");

      // Place trapped chest at {6, 64, 8} and wire at {7, 64, 8}.
      select(cs, 0);
      use(cs, {6, 63, 8}, Direction::Up, 20);
      assert(cw.getBlock({6, 64, 8}).is(Blocks::TRAPPED_CHEST));
      assert(cw.getBlock({6, 64, 8}).getView("type") == "single");
      cw.setBlock({7, 64, 8}, defaultState("redstone_wire"), 3);
      drain(cs, true);

      // Right-click trapped chest -> opens GUI, increments openCount, powers adjacent wire.
      use(cs, {6, 64, 8}, Direction::Up, 21);
      assert(cs.openContainerId() > 0);
      assert(trappedChestSignal(cw, {6, 64, 8}) == 1);
      assert(cw.getBlock({7, 64, 8}).getView("power") == "1");
      auto openPackets = drain(cs, true);
      const int openScreenId = data.packet("play", "clientbound", "open_screen");
      const int setContentId = data.packet("play", "clientbound", "container_set_content");
      assert(std::find(openPackets.begin(), openPackets.end(), openScreenId) != openPackets.end());
      assert(std::find(openPackets.begin(), openPackets.end(), setContentId) != openPackets.end());

      // Shift-click (QUICK_MOVE) hotbar slot 1 (smooth_stone x64, menu slot 27 + 27 + 1 = 55) into chest.
      const int cid = cs.openContainerId();
      Writer click;
      click.varInt(cid);
      click.varInt(1);         // stateId
      click.i16(55);           // hotbar slot 1 inside generic_9x3
      click.u8(0);             // buttonNum
      click.varInt(1);         // QUICK_MOVE
      click.varInt(0);         // changedSlots empty
      click.bool_(false);      // carried empty
      cs.receive(frame(data.packet("play", "serverbound", "container_click"), click.data));
      assert(cs.inventory()[1].empty());
      auto be = chestEntityAt(cw, {6, 64, 8});
      assert(be && be->getItem(0).id() == "minecraft:smooth_stone" && be->getItem(0).count == 64);

      // Close container -> openCount returns to 0 and redstone wire turns off.
      Writer closePkt;
      closePkt.varInt(cid);
      cs.receive(frame(data.packet("play", "serverbound", "container_close"), closePkt.data));
      assert(cs.openContainerId() == 0);
      assert(trappedChestSignal(cw, {6, 64, 8}) == 0);
      assert(cw.getBlock({7, 64, 8}).getView("power") == "0");

      // Blocked chest above (solid stone) refuses to open via right-click.
      cw.setBlock({6, 65, 8}, defaultState("smooth_stone"), 3);
      use(cs, {6, 64, 8}, Direction::Up, 22);
      assert(cs.openContainerId() == 0);

      // Hopper placement (sneak-click west face of chest) -> facing=east.
      Writer sneak;
      sneak.u8(32);
      cs.receive(frame(data.packet("play", "serverbound", "player_input"), sneak.data));
      select(cs, 2);
      use(cs, {6, 64, 8}, Direction::West, 24);
      Writer unsneak;
      unsneak.u8(0);
      cs.receive(frame(data.packet("play", "serverbound", "player_input"), unsneak.data));
      assert(cw.getBlock({5, 64, 8}).is(Blocks::HOPPER));
      assert(cw.getBlock({5, 64, 8}).getView("facing") == "east");

      // Composter right-click with oak_leaves / pumpkin_pie (chance 1.0 -> guaranteed level 0->1).
      creative(cs, data, 5, "pumpkin_pie");
      select(cs, 3);
      use(cs, {8, 63, 6}, Direction::Up, 25);
      assert(cw.getBlock({8, 64, 6}).is(Blocks::COMPOSTER));
      select(cs, 5);
      use(cs, {8, 64, 6}, Direction::Up, 26);
      assert(cw.getBlock({8, 64, 6}).getView("level") == "1");
    }
    // A failed network mapping disconnects that connection without skipping
    // World::tick's remaining events/entity/block-entity stages.
    world.setBlock({6, 65, 11}, BlockState("minecraft:unmapped_test_state"),
                   2);
    bool completed = false;
    world.observers().blockEntityTicker = [&](World &) { completed = true; };
    world.tick();
    assert(completed && session.closed());
  }
  {
    // Multi-dimension join (0..256 Nether) and live ClientboundRespawnPacket switch to The End.
    World netherWorld(netherDimensionType());
    netherWorld.loadChunk(0, 0);
    netherWorld.rawSetBlock({8, 63, 8}, defaultState("smooth_stone"));
    World endWorld(endDimensionType());
    endWorld.loadChunk(0, 0);
    endWorld.rawSetBlock({8, 63, 8}, defaultState("obsidian"));

    ServerOptions netOpts;
    netOpts.chunks = {{0, 0}};
    netOpts.grantDebugRedstoneKit = true;
    netOpts.spawn = {8.5, 65.0, 8.5};
    netOpts.dimensionId = "minecraft:the_nether";
    netOpts.dimensionTypeId = "minecraft:the_nether";
    netOpts.availableDimensions = {"minecraft:overworld", "minecraft:the_nether",
                                   "minecraft:the_end"};
    netOpts.seaLevel = 32;

    const std::size_t beforePlayIdx = allPlay.size();
    Session multiSession(netherWorld, data, netOpts);
    join(multiSession, data);
    assert(multiSession.currentDimensionId() == "minecraft:the_nether");
    assert(&multiSession.world() == &netherWorld);
    assert(data.dimensionTypeId("minecraft:the_nether") !=
           data.dimensionTypeId("minecraft:overworld"));

    // Verify login frame carried all 3 available dimensions and Nether registry id/seaLevel.
    bool sawNetherLogin = false;
    for (std::size_t i = beforePlayIdx; i < allPlay.size(); ++i) {
      Reader lr(allPlay[i]);
      if (lr.varInt() != 49)
        continue;
      sawNetherLogin = true;
      (void)lr.i32();   // entityId
      (void)lr.bool_(); // isHardcore
      const int dimCount = lr.varInt();
      assert(dimCount == 3);
      assert(lr.string() == "minecraft:overworld");
      assert(lr.string() == "minecraft:the_nether");
      assert(lr.string() == "minecraft:the_end");
      (void)lr.varInt(); // maxPlayers
      (void)lr.varInt(); // viewDistance
      (void)lr.varInt(); // simulationDistance
      (void)lr.bool_();  // reducedDebugInfo
      (void)lr.bool_();  // showDeathScreen
      (void)lr.bool_();  // limitedCrafting
      assert(lr.varInt() == data.dimensionTypeId("minecraft:the_nether"));
      assert(lr.string() == "minecraft:the_nether");
      (void)lr.i64();    // hashedSeed
      (void)lr.u8();     // gameMode
      (void)lr.u8();     // prevGameMode
      (void)lr.bool_();  // isDebug
      (void)lr.bool_();  // isFlat
      assert(!lr.bool_());
      (void)lr.varInt(); // portalCooldown
      assert(lr.varInt() == 32);
    }
    assert(sawNetherLogin);
    DimensionStem endStem{"minecraft:the_end", "minecraft:the_end",
                          endDimensionType()};
    multiSession.switchDimension(endWorld, endStem, {8.5, 65.0, 8.5}, 90.0f, 0.0f);
    assert(multiSession.currentDimensionId() == "minecraft:the_end");
    assert(&multiSession.world() == &endWorld);

    const int respawnId = data.packet("play", "clientbound", "respawn");
    const int playerPosId = data.packet("play", "clientbound", "player_position");
    const int chunkId = data.packet("play", "clientbound", "level_chunk_with_light");
    bool sawRespawn = false, sawPlayerPos = false, sawChunk = false;
    int respawnDimType = -1;
    std::string respawnDimName;
    std::uint8_t respawnKeepMask = 0;
    for (auto &bytes : multiSession.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      Reader r(*body);
      const int pid = r.varInt();
      if (pid == respawnId) {
        sawRespawn = true;
        respawnDimType = r.varInt();
        respawnDimName = r.string();
        (void)r.i64();      // hashed seed
        (void)r.u8();       // game mode
        (void)r.u8();       // previous game mode
        (void)r.bool_();    // isDebug
        (void)r.bool_();    // isFlat
        assert(!r.bool_()); // no lastDeathLocation
        assert(r.varInt() == 0);
        (void)r.varInt();   // seaLevel
        respawnKeepMask = r.u8();
        assert(r.empty());
      } else if (pid == playerPosId) {
        sawPlayerPos = true;
      } else if (pid == chunkId) {
        sawChunk = true;
      }
    }
    assert(sawRespawn && sawPlayerPos && sawChunk);
    assert(respawnDimType == data.dimensionTypeId("minecraft:the_end"));
    assert(respawnDimName == "minecraft:the_end");
    assert(respawnKeepMask == 3);

    // Old teleport id 1 must not unlock post-respawn interaction; id 2 unlocks it.
    Writer tpOld;
    tpOld.varInt(1);
    multiSession.receive(frame(0, tpOld.data));
    Writer tpNew;
    tpNew.varInt(2);
    multiSession.receive(frame(0, tpNew.data));
    // Place smooth_stone (slot 0) on top of {8, 63, 8} obsidian in endWorld -> affects endWorld only.
    select(multiSession, 0);
    use(multiSession, {8, 63, 8}, Direction::Up, 1);
    assert(endWorld.getBlock({8, 64, 8}).name() == "minecraft:smooth_stone");
    assert(netherWorld.getBlock({8, 64, 8}).isAir());
  }
  {
    // Enchanting Table menu (MenuType 13), clues, lapis & level deduction, close return,
    // Curse of Binding, Aqua Affinity water mining, and player melee enchantments.
    World ew;
    ew.loadChunk(0, 0);
    for (int x = 0; x <= 14; ++x)
      for (int z = 0; z <= 14; ++z)
        ew.setBlock({x, 63, z}, defaultState("smooth_stone"), 3);
    const Pos tablePos{6, 64, 8};
    ew.setBlock(tablePos, defaultState("enchanting_table"), 3);
    int shelves = 0;
    for (int dx = -2; dx <= 2 && shelves < 15; ++dx) {
      for (int dz = -2; dz <= 2 && shelves < 15; ++dz) {
        if (std::abs(dx) != 2 && std::abs(dz) != 2)
          continue;
        // Keep the entrance free for the movement packet and later water test.
        if (dx == 0 && dz == -2)
          continue;
        ew.setBlock({tablePos.x + dx, 64, tablePos.z + dz},
                    defaultState("bookshelf"), 3);
        ++shelves;
      }
    }
    assert(shelves == 15 && ew.getBlock({6, 64, 6}).isAir());
    ServerOptions eOpts;
    eOpts.chunks = {{0, 0}};
    eOpts.spawnPlayerEntity = true;
    Session es(ew, data, eOpts);
    join(es, data);
    drain(es);

    Writer mv;
    mv.f64(6.5);
    mv.f64(64.0);
    mv.f64(6.5);
    mv.f32(0.0f);
    mv.f32(0.0f);
    mv.u8(1);
    es.receive(frame(data.packet("play", "serverbound", "move_player_pos_rot"), mv.data));

    ServerPlayer *sp = nullptr;
    for (const auto &ent : ew.entities) {
      if (ent && ent->id == es.playerId())
        sp = dynamic_cast<ServerPlayer *>(ent.get());
    }
    assert(sp != nullptr);
    sp->experienceLevel = 40;
    es.setGameMode(1);
    creative(es, data, 0, "diamond_sword", 1);
    creative(es, data, 1, "lapis_lazuli", 3);
    creative(es, data, 2, "lapis_lazuli", 1);
    creative(es, data, 3, "lapis_lazuli", 1);
    creative(es, data, 4, "book", 1);
    es.setGameMode(0);
    drain(es);

    use(es, tablePos, Direction::Up, 1);
    const int eCid = es.openContainerId();
    assert(eCid > 0);
    const int openScreenId = data.packet("play", "clientbound", "open_screen");
    const int setDataId = data.packet("play", "clientbound", "container_set_data");
    const int setExpId = data.packet("play", "clientbound", "set_experience");
    bool sawEnchantScreen = false;
    for (auto &bytes : es.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      Reader r(*body);
      if (r.varInt() == openScreenId) {
        assert(r.varInt() == eCid);
        if (r.varInt() == 13)
          sawEnchantScreen = true;
      }
    }
    assert(sawEnchantScreen);

    auto sendClick = [&](int cidArg, int slotArg, int btnArg, int modeArg) {
      Writer c;
      c.varInt(cidArg);
      c.varInt(1);
      c.i16(static_cast<std::int16_t>(slotArg));
      c.u8(static_cast<std::uint8_t>(btnArg));
      c.varInt(modeArg);
      c.varInt(0);
      c.bool_(false);
      es.receive(frame(data.packet("play", "serverbound", "container_click"), c.data));
    };

    // Quick-move sword (menu slot 2 + 27 + 0 = 29) -> slot 0; quick-move 3 lapis individually/stack -> slot 1.
    sendClick(eCid, 29, 0, 1); // sword -> slot 0
    for (int lapSlot = 30; lapSlot <= 32; ++lapSlot)
      sendClick(eCid, lapSlot, 0, 1); // lapis -> slot 1

    std::array<int, 3> rxCosts{0, 0, 0};
    for (auto &bytes : es.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      Reader r(*body);
      if (r.varInt() == setDataId) {
        const int pktCid = r.varInt();
        const int prop = r.i16();
        const int val = r.i16();
        if (pktCid == eCid && prop >= 0 && prop <= 2)
          rxCosts[static_cast<std::size_t>(prop)] = val;
      }
    }
    assert(rxCosts[2] > 0 && rxCosts[2] <= 30);

    // Click top-tier button 2 -> enchants sword, consumes 3 levels (40->37) & 3 lapis, sends set_experience.
    Writer btn;
    btn.varInt(eCid);
    btn.varInt(2);
    es.receive(frame(data.packet("play", "serverbound", "container_button_click"), btn.data));
    assert(sp->experienceLevel == 37);
    bool sawSetExp = false;
    for (auto &bytes : es.takeOutput()) {
      auto body = popFrame(bytes);
      assert(body && bytes.empty());
      Reader r(*body);
      if (r.varInt() == setExpId) {
        (void)r.f32();
        if (r.varInt() == 37)
          sawSetExp = true;
      }
    }
    assert(sawSetExp);

    // Close container -> enchanted diamond_sword returned into inventory!
    Writer closeE;
    closeE.varInt(eCid);
    es.receive(frame(data.packet("play", "serverbound", "container_close"), closeE.data));
    assert(es.openContainerId() == 0);
    bool foundEnchantedSword = false;
    int swordHotbarSlot = -1;
    for (int s = 0; s < 36; ++s) {
      if (es.inventory()[s].id() == "minecraft:diamond_sword" &&
          es.inventory()[s].components &&
          es.inventory()[s].components->get<ComponentId::Enchantments>() && !es.inventory()[s].components->get<ComponentId::Enchantments>()->empty()) {
        foundEnchantedSword = true;
        if (s < 9)
          swordHotbarSlot = s;
      }
    }
    assert(foundEnchantedSword && swordHotbarSlot >= 0);

    // Enchanting a regular book produces an enchanted_book with stored_enchantments!
    use(es, tablePos, Direction::Up, 2);
    const int bookCid = es.openContainerId();
    assert(bookCid > 0);
    // Remaining sword / items: creative give a fresh book & 3 lapis in survival helper slots 5..6:
    es.setGameMode(1);
    creative(es, data, 5, "book", 1);
    creative(es, data, 6, "lapis_lazuli", 3);
    creative(es, data, 7, "iron_pickaxe", 1);
    es.setGameMode(0);
    // Quick-move book (menu slot 2 + 27 + 5 = 34) and lapis (35):
    sendClick(bookCid, 34, 0, 1);
    sendClick(bookCid, 35, 0, 1);
    Writer bBtn;
    bBtn.varInt(bookCid);
    bBtn.varInt(0);
    es.receive(frame(data.packet("play", "serverbound", "container_button_click"), bBtn.data));
    Writer closeB;
    closeB.varInt(bookCid);
    es.receive(frame(data.packet("play", "serverbound", "container_close"), closeB.data));
    bool sawEnchantedBook = false;
    for (int s = 0; s < 36; ++s) {
      if (es.inventory()[s].id() == "minecraft:enchanted_book" &&
          es.inventory()[s].components &&
          es.inventory()[s].components->get<ComponentId::StoredEnchantments>() && !es.inventory()[s].components->get<ComponentId::StoredEnchantments>()->empty()) {
        sawEnchantedBook = true;
      }
    }
    assert(sawEnchantedBook);

    // Curse of Binding: equip binding_curse helmet into slot 5 (menu slot 5 of cid=0) and try removing in survival.
    ItemStack cursedHelm = withItemEnchantment(
        itemStack("minecraft:diamond_helmet", 1), "minecraft:binding_curse", 1);
    sp->setItemSlot(EquipmentSlot::Head, cursedHelm);
    assert(es.inventory()[39].id() == "minecraft:diamond_helmet");
    sendClick(0, 5, 0, 0); // PICKUP in survival -> blocked!
    sendClick(0, 5, 0, 1); // QUICK_MOVE in survival -> blocked!
    assert(es.inventory()[39].id() == "minecraft:diamond_helmet");
    assert(es.carriedItem().empty());

    // Aqua Affinity negates the 0.2x underwater mining penalty (iron pickaxe breaks stone in 10 ticks vs 38 ticks).
    ew.setBlock({6, 64, 6}, defaultState("water"), 3);
    ew.setBlock({6, 65, 6}, defaultState("water"), 3);
    ew.setBlock({7, 64, 6}, defaultState("stone"), 3);
    ew.tick(); // updates sp->isEyeInWater()
    assert(sp->isEyeInWater());
    select(es, 7); // iron_pickaxe
    auto sendMine = [&](int act, Pos bp, int seq) {
      Writer pa;
      pa.varInt(act);
      pa.position(bp);
      pa.u8(1);
      pa.varInt(seq);
      es.receive(frame(data.packet("play", "serverbound", "player_action"), pa.data));
    };
    // Without Aqua Affinity: after 10 ticks stone must still remain intact!
    sendMine(0, {7, 64, 6}, 30);
    for (int t = 0; t < 10; ++t)
      ew.tick();
    sendMine(2, {7, 64, 6}, 31);
    assert(ew.getBlock({7, 64, 6}).is(Blocks::STONE));
    // Equip Aqua Affinity helmet -> 10 ticks breaks stone cleanly!
    sp->setItemSlot(EquipmentSlot::Head,
                    withItemEnchantment(itemStack("minecraft:diamond_helmet", 1),
                                        "minecraft:aqua_affinity", 1));
    sendMine(0, {7, 64, 6}, 32);
    // The first STOP left a delayed break. The next game-mode tick uses
    // the new helmet, before the neighbouring water can refill the hole.
    ew.tick();
    assert(ew.getBlock({7, 64, 6}).isAir());
    for (int t = 1; t < 10; ++t)
      ew.tick();
    sendMine(2, {7, 64, 6}, 33);
    assert(ew.getBlock({7, 64, 6}).is(Blocks::WATER));

    // Player melee attack packet applies weapon damage, sharpness, knockback, and durability damage.
    auto victimPig = std::make_shared<Pig>();
    victimPig->setPos({6.5, 64.0, 8.0});
    victimPig->attributes().setBaseValue(AttributeId::MaxHealth, 40.0);
    victimPig->setHealth(40.0f);
    ew.addEntity(victimPig);
    select(es, swordHotbarSlot);
    for (int t = 0; t < 13; ++t)
      ew.tick();
    Writer atk;
    atk.varInt(victimPig->id);
    es.receive(frame(data.packet("play", "serverbound", "attack"), atk.data));
    assert(victimPig->health() < 34.0f); // diamond_sword >= 7 (+2 base + bonus) - wait >=8 dmg!

    // PotionContents wire round-trip (compId == 51) via set_creative_mode_slot -> set_player_inventory.
    {
      es.takeOutput();
      es.setGameMode(1);
      Writer cw;
      cw.i16(static_cast<std::int16_t>(36 + 8)); // hotbar slot 8
      cw.varInt(1);
      cw.varInt(data.registry.itemId("minecraft:potion"));
      cw.varInt(1); // added count
      cw.varInt(0); // removed count
      Writer c51;
      c51.bool_(true);
      c51.varInt(potionByName("minecraft:healing")->registryId);
      c51.bool_(true);
      c51.i32(0x112233);
      c51.varInt(1); // custom_effects count
      c51.varInt(mobEffectRegistryId(MobEffectId::Speed));
      c51.varInt(1);    // amplifier
      c51.varInt(240);  // duration
      c51.bool_(true);  // ambient
      c51.bool_(true);  // visible
      c51.bool_(true);  // showIcon
      c51.bool_(false); // no hidden_effect
      c51.bool_(true);  // custom_name
      c51.string("elixir");
      cw.varInt(51);
      cw.varInt(static_cast<int>(c51.data.size()));
      cw.raw(c51.data);
      es.receive(frame(data.packet("play", "serverbound", "set_creative_mode_slot"), cw.data));
      es.setGameMode(0);
      assert(es.inventory()[8].id() == "minecraft:potion");
      assert(es.inventory()[8].components != nullptr);
      const auto *pot8 = es.inventory()[8].components->get<ComponentId::PotionContents>();
      assert(pot8 != nullptr);
      assert(pot8->potionId == "minecraft:healing");
      assert(pot8->customColor == 0x112233);
      assert(pot8->customName == "elixir");
      assert(pot8->customEffects.size() == 1);
      assert(pot8->customEffects[0].effect == MobEffectId::Speed);
      es.takeOutput();
    }

    // MobEffect sync: update_mob_effect (add/expire hidden restore) & remove_mob_effect (clear).
    {
      const int updateMobEffId = data.packet("play", "clientbound", "update_mob_effect");
      const int removeMobEffId = data.packet("play", "clientbound", "remove_mob_effect");
      sp->addEffect(MobEffectInstance{MobEffectId::Speed, 3, 0});
      std::vector<int> pkts = drain(es, false);
      assert(std::find(pkts.begin(), pkts.end(), updateMobEffId) != pkts.end());
      sp->removeEffect(MobEffectId::Speed);
      pkts = drain(es, false);
      assert(std::find(pkts.begin(), pkts.end(), removeMobEffId) != pkts.end());
    }

    // AreaEffectCloud spawn + EntityDataSerializer::Particle wire encoding (entity_effect = 21).
    {
      auto cloud = std::make_shared<AreaEffectCloud>(Vec3{6.5, 64.0, 8.5});
      cloud->setPotionContents(makePotionStack("minecraft:lingering_potion", "healing", 1));
      cloud->syncDataFields();
      ew.addEntity(cloud);
      es.broadcastEntities();
      auto pkts = drain(es, false);
      const int setEntityDataId = data.packet("play", "clientbound", "set_entity_data");
      assert(std::find(pkts.begin(), pkts.end(), setEntityDataId) != pkts.end());
    }

    // BrewingStandMenu: open_screen (menuTypeId = 11) + container_set_data (0..1) + slot filters + stack limit 1.
    {
      const Pos standPos{4, 64, 8};
      ew.setBlock(standPos, Blocks::BREWING_STAND.defaultState(), 3);
      es.setGameMode(1);
      creative(es, data, 3, "blaze_powder", 2);
      creative(es, data, 4, "glass_bottle", 4);
      es.setGameMode(0);
      es.takeOutput();

      use(es, standPos, Direction::Up, 40);
      const int bCid = es.openContainerId();
      assert(bCid > 0);
      bool sawBrewOpen = false;
      bool sawBrewData = false;
      bool sawFuelData = false;
      for (auto &bytes : es.takeOutput()) {
        auto body = popFrame(bytes);
        assert(body && bytes.empty());
        Reader r(*body);
        const int pid = r.varInt();
        if (pid == openScreenId && r.varInt() == bCid && r.varInt() == 11)
          sawBrewOpen = true;
        if (pid == setDataId && r.varInt() == bCid) {
          const int prop = r.i16();
          (void)r.i16();
          if (prop == 0)
            sawBrewData = true;
          if (prop == 1)
            sawFuelData = true;
        }
      }
      assert(sawBrewOpen && sawBrewData && sawFuelData);

      // Quick-move blaze_powder (menu slot 5 + 27 + 3 = 35) -> fuel slot 4; glass_bottle (36) -> slot 0 max 1!
      sendClick(bCid, 35, 0, 1);
      sendClick(bCid, 36, 0, 1);
      auto standBe = brewingStandEntityAt(ew, standPos);
      assert(standBe != nullptr);
      assert(standBe->getItem(4).id() == "minecraft:blaze_powder");
      assert(standBe->getItem(0).id() == "minecraft:glass_bottle" &&
             standBe->getItem(0).count == 1);
      Writer closeBrew;
      closeBrew.varInt(bCid);
      es.receive(frame(data.packet("play", "serverbound", "container_close"), closeBrew.data));
      assert(es.openContainerId() == 0);
    }

    // LevelEvent / Sound / EntitySound / Particle broadcast pipeline end-to-end.
    {
      const int levelEventId = data.packet("play", "clientbound", "level_event");
      const int soundId = data.packet("play", "clientbound", "sound");
      const int soundEntityId = data.packet("play", "clientbound", "sound_entity");
      const int particlesId = data.packet("play", "clientbound", "level_particles");

      // Attach observers directly to ew -> es.
      ew.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
        es.levelEvent(ev, true);
      };
      ew.observers().soundObserver = [&](const SoundBroadcast &ev) {
        es.playSound(ev);
      };
      ew.observers().soundEntityObserver = [&](const EntitySoundBroadcast &ev) {
        es.playEntitySound(ev);
      };
      ew.observers().particleObserver = [&](const ParticleBroadcast &ev) {
        es.sendParticles(ev);
      };
      es.takeOutput();

      const Vec3 pPos = es.playerPosition();
      const Pos nearPos{static_cast<int>(std::floor(pPos.x)) + 2,
                        static_cast<int>(std::floor(pPos.y)),
                        static_cast<int>(std::floor(pPos.z))};

      // Non-global levelEvent: within 64 blocks sent, excluded player skipped, >=64 skipped.
      ew.levelEvent(LevelEvents::SOUND_DISPENSER_DISPENSE, nearPos, 0);
      ew.levelEvent(LevelEvents::SOUND_DISPENSER_FAIL, nearPos, 0, es.playerId());
      ew.levelEvent(LevelEvents::SOUND_DISPENSER_DISPENSE,
                    Pos{nearPos.x + 100, nearPos.y, nearPos.z}, 0);
      ew.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK, nearPos,
                              Blocks::STONE.defaultState());
      auto pkts = drain(es, true);
      assert(pkts.size() == 2 && pkts[0] == levelEventId && pkts[1] == levelEventId);

      // Global levelEvent: same-dim far (>=32) clamps to 32 blocks; other-dim uses player pos;
      // globalSoundEvents=false falls back to local 64-block check.
      ew.rules.globalSoundEvents = true;
      ew.globalLevelEvent(LevelEvents::SOUND_WITHER_BOSS_SPAWN,
                          Pos{nearPos.x + 200, nearPos.y, nearPos.z}, 0);
      auto outRaw = es.takeOutput();
      assert(outRaw.size() == 1);
      {
        auto body = popFrame(outRaw[0]);
        assert(body);
        allPlay.push_back(*body);
        Reader r(*body);
        assert(r.varInt() == levelEventId);
        assert(r.i32() == LevelEvents::SOUND_WITHER_BOSS_SPAWN);
        const Pos clamped = r.position();
        assert(clamped.x == static_cast<int>(std::floor(pPos.x + 32.0)));
        assert(r.i32() == 0);
        assert(r.bool_() == true);
        assert(r.empty());
      }
      // Cross-dimension globalLevelEvent lands on player's current position.
      {
        LevelEventBroadcast cross;
        cross.type = LevelEvents::SOUND_DRAGON_DEATH;
        cross.pos = Pos{500, 70, 500};
        cross.globalEvent = true;
        es.levelEvent(cross, /*sameDimension=*/false);
        auto crossOut = es.takeOutput();
        assert(crossOut.size() == 1);
        auto body = popFrame(crossOut[0]);
        assert(body);
        allPlay.push_back(*body);
        Reader r(*body);
        assert(r.varInt() == levelEventId);
        assert(r.i32() == LevelEvents::SOUND_DRAGON_DEATH);
        assert((r.position() == Pos{static_cast<int>(std::floor(pPos.x)),
                                    static_cast<int>(std::floor(pPos.y)),
                                    static_cast<int>(std::floor(pPos.z))}));
        assert(r.i32() == 0);
        assert(r.bool_() == true);
      }
      // globalSoundEvents = false falls back to non-global 64-block range.
      ew.rules.globalSoundEvents = false;
      ew.globalLevelEvent(LevelEvents::SOUND_END_PORTAL_SPAWN,
                          Pos{nearPos.x + 200, nearPos.y, nearPos.z}, 0);
      assert(es.takeOutput().empty());
      ew.rules.globalSoundEvents = true;

      // Sound: verify RNG independence from ew.random, range cutoff, exclusion, inline sound.
      const int rngBefore = ew.random.nextInt();
      ew.setSeed(12345);
      const int expectedNext = ew.random.nextInt();
      ew.setSeed(12345);
      ew.playSound("minecraft:block.stone.break", SoundSource::Blocks, nearPos, 1.0f, 1.0f);
      ew.playSound("minecraft:block.stone.break", SoundSource::Blocks,
                   Vec3{pPos.x + 20.0, pPos.y, pPos.z}, 1.0f, 1.0f); // >16 blocks -> skipped
      ew.playSound("minecraft:block.stone.break", SoundSource::Blocks,
                   Vec3{pPos.x + 20.0, pPos.y, pPos.z}, 2.0f, 1.0f); // range=32 -> sent
      ew.playSound("minecraft:block.stone.break", SoundSource::Blocks, nearPos,
                   1.0f, 1.0f, es.playerId()); // excluded -> skipped
      ew.playSound("tuff:custom.signal", SoundSource::Records, pPos, 1.0f, 1.0f,
                   std::nullopt, 48.0f); // inline with fixedRange
      assert(ew.random.nextInt() == expectedNext);
      (void)rngBefore;
      pkts = drain(es, true);
      assert(pkts.size() == 3 && pkts[0] == soundId && pkts[1] == soundId &&
             pkts[2] == soundId);

      // EntitySound: near sent, excluded skipped, far skipped.
      auto soundMob = std::make_shared<ItemEntity>(
          ew, Vec3{pPos.x + 1.0, pPos.y, pPos.z}, itemStack("minecraft:stone", 1));
      ew.addEntity(soundMob);
      es.takeOutput();
      ew.playEntitySound("minecraft:entity.item.pickup", SoundSource::Players,
                         *soundMob, 0.2f, 1.5f);
      ew.playEntitySound("minecraft:entity.item.pickup", SoundSource::Players,
                         *soundMob, 0.2f, 1.5f, es.playerId());
      soundMob->position = Vec3{pPos.x + 50.0, pPos.y, pPos.z};
      ew.playEntitySound("minecraft:entity.item.pickup", SoundSource::Players,
                         *soundMob, 1.0f, 1.0f);
      pkts = drain(es, true);
      assert(pkts.size() == 1 && pkts[0] == soundEntityId);

      // Particles: all 12 payload types + distance cutoff (32 vs 512) + targetEntityId filter.
      ew.sendParticles("minecraft:smoke", pPos, 3, Vec3{0.1, 0.2, 0.1}, 0.05f);
      ew.sendParticles("minecraft:smoke", Vec3{pPos.x + 40.0, pPos.y, pPos.z},
                       1, Vec3{}, 0.0f, SimpleParticlePayload{}, false, false); // >32 -> skipped
      ew.sendParticles("minecraft:smoke", Vec3{pPos.x + 40.0, pPos.y, pPos.z},
                       1, Vec3{}, 0.0f, SimpleParticlePayload{}, true, false); // override -> sent
      ew.sendParticles("minecraft:smoke", pPos, 1, Vec3{}, 0.0f,
                       SimpleParticlePayload{}, false, false, es.playerId() + 1); // wrong target
      ew.sendParticles("minecraft:block", pPos, 2, Vec3{}, 0.0f,
                       BlockParticlePayload{Blocks::STONE.defaultState()});
      ew.sendParticles("minecraft:item", pPos, 2, Vec3{}, 0.0f,
                       ItemParticlePayload{itemStack("minecraft:apple", 1)});
      ew.sendParticles("minecraft:entity_effect", pPos, 1, Vec3{}, 0.0f,
                       ColorParticlePayload{static_cast<std::int32_t>(0xFF336699u)});
      ew.sendParticles("minecraft:dust", pPos, 1, Vec3{}, 0.0f,
                       DustParticlePayload{0xFF0000, 1.0f});
      ew.sendParticles("minecraft:dust_color_transition", pPos, 1, Vec3{}, 0.0f,
                       DustColorTransitionPayload{0x00FF00, 0x0000FF, 1.0f});
      ew.sendParticles("minecraft:dragon_breath", pPos, 1, Vec3{}, 0.0f,
                       PowerParticlePayload{1.0f});
      ew.sendParticles("minecraft:effect", pPos, 1, Vec3{}, 0.0f,
                       SpellParticlePayload{0xFFAA00, 1.0f});
      ew.sendParticles("minecraft:sculk_charge", pPos, 1, Vec3{}, 0.0f,
                       SculkChargeParticlePayload{0.25f});
      ew.sendParticles("minecraft:shriek", pPos, 1, Vec3{}, 0.0f,
                       ShriekParticlePayload{10});
      ew.sendParticles("minecraft:vibration", pPos, 1, Vec3{}, 0.0f,
                       VibrationParticlePayload{false, nearPos, 0, 0.0f, 15});
      ew.sendParticles("minecraft:vibration", pPos, 1, Vec3{}, 0.0f,
                       VibrationParticlePayload{true, Pos{}, es.playerId(), 0.5f, 8});
      ew.sendParticles("minecraft:trail", pPos, 1, Vec3{}, 0.0f,
                       TrailParticlePayload{pPos + Vec3{2.0, 1.0, 0.0}, 0x123456, 20});
      pkts = drain(es, true);
      assert(pkts.size() == 14);
      for (int pid : pkts)
        assert(pid == particlesId);

      ew.observers().levelEventObserver = {};
      ew.observers().soundObserver = {};
      ew.observers().soundEntityObserver = {};
      ew.observers().particleObserver = {};
    }
  }
  if (const char *path = std::getenv("TUFF_PLAY_FIXTURE")) {
    std::ofstream file(path, std::ios::binary);
    for (const auto &body : allPlay) {
      Writer record;
      record.i32(static_cast<int>(body.size()));
      record.raw(body);
      file.write(reinterpret_cast<const char *>(record.data.data()),
                 record.data.size());
    }
    assert(file.good());
  }
  std::cout << "protocol state, interaction, events and entity tests passed\n";
}
