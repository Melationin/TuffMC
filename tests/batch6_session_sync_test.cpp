#include "tuff/world/entity/mob/tamable_and_pets.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/entity/decoration/display_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/vehicle/minecart.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/scores/boss_bar.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("batch6_session_sync_test failed: " + msg);
}

struct DecodedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<DecodedPacket> drainPackets(Session &session) {
  std::vector<DecodedPacket> out;
  for (auto &raw : session.takeOutput()) {
    auto body = popFrame(raw);
    require(body.has_value() && raw.empty(), "valid packet frame");
    Reader r(*body);
    const int id = r.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
                  body->end());
    out.push_back({id, std::move(payload)});
  }
  return out;
}

void lpVector(Writer &out, Vec3 value) {
  auto clean = [](double n) {
    return std::isnan(n) ? 0.0
                         : std::clamp(n, -1.7179869183E10, 1.7179869183E10);
  };
  const double x = clean(value.x), y = clean(value.y), z = clean(value.z);
  const double length = std::max({std::abs(x), std::abs(y), std::abs(z)});
  if (length < 3.051944088384301E-5) {
    out.u8(0);
    return;
  }
  const auto scale = static_cast<std::uint64_t>(std::ceil(length));
  const auto pack = [scale](double n) {
    return static_cast<std::uint64_t>(
        std::floor((n / scale * 0.5 + 0.5) * 32766.0 + 0.5));
  };
  const bool partial = scale > 3;
  auto bits = (scale & 3) | (partial ? 4 : 0) | (pack(x) << 3) |
              (pack(y) << 18) | (pack(z) << 33);
  out.u8(static_cast<std::uint8_t>(bits));
  out.u8(static_cast<std::uint8_t>(bits >> 8));
  out.i32(static_cast<std::int32_t>(bits >> 16));
  if (partial)
    out.varInt(static_cast<std::int32_t>(scale >> 2));
}

void joinToPlay(Session &session, const ProtocolData &data,
                std::string_view name = "Batch6User") {
  Writer hs;
  hs.varInt(775);
  hs.string("localhost");
  hs.i16(25565);
  hs.varInt(2);
  session.receive(frame(0, hs.data));

  Writer hello;
  hello.string(name);
  hello.raw(Uuid{});
  session.receive(frame(0, hello.data));
  (void)drainPackets(session);

  session.receive(frame(3, {})); // login_acknowledged
  (void)drainPackets(session);

  Writer kp;
  kp.varInt(0);
  session.receive(frame(
      data.packet("configuration", "serverbound", "select_known_packs"),
      kp.data));
  (void)drainPackets(session);

  session.receive(frame(
      data.packet("configuration", "serverbound", "finish_configuration"), {}));
  require(session.phase() == Phase::Play, "session entered Play");
  (void)drainPackets(session);

  Writer tpAck;
  tpAck.varInt(1);
  session.receive(frame(
      data.packet("play", "serverbound", "accept_teleportation"), tpAck.data));
  (void)drainPackets(session);
}

void loadFloor(World &world, int minCx, int maxCx, int minCz, int maxCz,
               int y = 63) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, y, cz * 16 + lz},
                         Blocks::STONE.defaultState(), 2);
        }
      }
    }
  }
}

void sendMovePosRot(Session &session, const ProtocolData &data, Vec3 pos,
                    float yaw, float pitch, bool onGround,
                    bool horizontalCollision = false) {
  Writer w;
  w.f64(pos.x);
  w.f64(pos.y);
  w.f64(pos.z);
  w.f32(yaw);
  w.f32(pitch);
  w.u8(static_cast<std::uint8_t>((onGround ? 1 : 0) |
                                 (horizontalCollision ? 2 : 0)));
  session.receive(
      frame(data.packet("play", "serverbound", "move_player_pos_rot"), w.data));
}

void sendAttackPacket(Session &session, const ProtocolData &data, int targetId) {
  Writer w;
  w.varInt(targetId);
  session.receive(frame(data.packet("play", "serverbound", "attack"), w.data));
}

void sendInteractPacket(Session &session, const ProtocolData &data,
                        int targetId, int hand, Vec3 loc = {},
                        bool secondary = false) {
  Writer w;
  w.varInt(targetId);
  w.varInt(hand);
  lpVector(w, loc);
  w.bool_(secondary);
  session.receive(
      frame(data.packet("play", "serverbound", "interact"), w.data));
}

void testMaceSmashAndInteractionRange(const ProtocolData &data) {
  World world;
  loadFloor(world, -1, 1, -1, 1);
  std::vector<int> levelEvents;
  std::vector<std::string> sounds;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev.type);
  };
  world.observers().soundObserver = [&](const SoundBroadcast &sb) {
    sounds.push_back(sb.soundId);
  };

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinToPlay(session, data, "MaceTester");
  session.setGameMode(0);
  auto sp = session.playerEntity();
  require(sp != nullptr, "playerEntity attached");

  ItemStack mace = withItemEnchantment(itemStack(Items::MACE, 1),
                                       "minecraft:density", 2);
  sp->setItemSlot(EquipmentSlot::MainHand, mace);
  sp->attackStrengthTicker = 100;

  auto target = std::make_shared<Zombie>("minecraft:zombie");
  target->attributes().ensure(AttributeId::Armor).setBaseValue(0.0);
  target->attributes().ensure(AttributeId::MaxHealth).setBaseValue(200.0);
  target->setHealth(200.0f);
  target->setNoAi(true);
  target->setPos({5.5, 64.0, 4.5});
  target->onGround = true;
  world.addEntity(target);

  auto bystander = std::make_shared<Cow>("minecraft:cow");
  bystander->setNoAi(true);
  bystander->setPos({6.5, 64.0, 4.5});
  bystander->onGround = true;
  world.addEntity(bystander);

  // Move up and fall > 1.5 blocks to trigger real 26.1 Mace smash through Session::attack.
  sendMovePosRot(session, data, {4.5, 67.0, 4.5}, 0.0f, 0.0f, false);
  sendMovePosRot(session, data, {4.5, 65.0, 4.5}, 0.0f, 0.0f, false);
  sp->setSprinting(true); // suppress crit multiplier for exact smash sum check
  require(sp->fallDistance >= 2.0, "fallDistance accumulated from movement");
  (void)drainPackets(session);

  sendAttackPacket(session, data, target->id);
  const float dmgDealt = 200.0f - target->health();
  // Raw mace (6.0) + smash bonus (4*2=8) + density 2 (2*0.5*2=2) = 16.0
  require(std::abs(dmgDealt - 16.0f) < 1e-3f,
          "Mace smash + density dealt expected damage through Session");
  require(sp->fallDistance == 0.0, "Mace smash reset fallDistance");
  require(sp->deltaMovement.y >= 0.01, "Mace smash applied upward rebound");
  require(bystander->deltaMovement.y > 0.5,
          "Mace smash applied 3.5m AoE knockback wave");
  require(std::find(levelEvents.begin(), levelEvents.end(),
                    LevelEvents::PARTICLES_SMASH_ATTACK) != levelEvents.end(),
          "Mace smash emitted PARTICLES_SMASH_ATTACK");
  require(std::find(sounds.begin(), sounds.end(),
                    "minecraft:item.mace.smash_ground") != sounds.end(),
          "Mace smash emitted smash_ground sound");

  // Entity interaction range enforcement (attribute-driven, not hardcoded 36.0!).
  sendMovePosRot(session, data, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  sp->setItemSlot(EquipmentSlot::MainHand, itemStack(Items::DIAMOND_SWORD, 1));
  for (int t = 0; t < 20; ++t)
    world.tick();

  auto farTarget = std::make_shared<Zombie>("minecraft:zombie");
  farTarget->attributes().ensure(AttributeId::Armor).setBaseValue(0.0);
  farTarget->attributes().ensure(AttributeId::MaxHealth).setBaseValue(40.0);
  farTarget->setHealth(40.0f);
  farTarget->setNoAi(true);
  farTarget->setPos({11.5, 64.0, 4.5}); // 7.0 blocks away (> 6.0 old limit)
  world.addEntity(farTarget);

  sendAttackPacket(session, data, farTarget->id);
  require(farTarget->health() == 40.0f,
          "default entity_interaction_range rejects 7.0m attack");

  sp->attributes()
      .ensure(AttributeId::EntityInteractionRange)
      .addOrUpdateTransientModifier(
          AttributeModifier{"test:long_reach", 6.0, AttributeOp::AddValue});
  sp->attackStrengthTicker = 100;
  sendAttackPacket(session, data, farTarget->id);
  require(farTarget->health() < 40.0f,
          "expanded entity_interaction_range allows 7.0m attack beyond 6.0m");

  // Also test interact() with entity_interaction_range + OffHand fallback!
  auto wolf = std::make_shared<Wolf>("minecraft:wolf");
  wolf->setNoAi(true);
  wolf->setPos({11.5, 64.0, 5.5}); // ~7.07m away
  world.addEntity(wolf);

  // Put a bone in OffHand (slot 40) while MainHand holds a non-food stick.
  session.setGameMode(1);
  Writer cs;
  cs.i16(45); // OffHand protocol slot
  cs.varInt(1);
  cs.varInt(data.registry.itemId("minecraft:bone"));
  cs.varInt(0);
  cs.varInt(0);
  session.receive(frame(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cs.data));
  session.setGameMode(0);
  const int bonesBefore = session.inventory()[40].count;
  require(bonesBefore == 1, "bone placed in offhand");

  sendInteractPacket(session, data, wolf->id, 1, {0.1, 0.5, 0.1}, false);
  require(session.inventory()[40].count == 0,
          "OffHand interact consumed bone at expanded entity_interaction_range");
}

void testTrackingMarkerLeashAttributesAndCircularView(const ProtocolData &data) {
  World world;
  // Load 11x11 chunks around (0,0)
  for (int cx = -5; cx <= 5; ++cx)
    for (int cz = -5; cz <= 5; ++cz)
      world.loadChunk(cx, cz);

  ServerOptions opts;
  opts.spawn = {8.5, 65.0, 8.5};
  opts.viewDistance = 4;
  opts.unlimitedNetwork = true;
  for (int cx = -5; cx <= 5; ++cx)
    for (int cz = -5; cz <= 5; ++cz)
      opts.chunks.emplace_back(cx, cz);

  Session session(world, data, opts);
  const int chunkId = data.packet("play", "clientbound", "level_chunk_with_light");
  std::set<std::pair<int, int>> sentChunks;
  {
    Writer hs;
    hs.varInt(775);
    hs.string("localhost");
    hs.i16(25565);
    hs.varInt(2);
    session.receive(frame(0, hs.data));
    Writer hello;
    hello.string("Tracker");
    hello.raw(Uuid{});
    session.receive(frame(0, hello.data));
    (void)drainPackets(session);
    session.receive(frame(3, {}));
    (void)drainPackets(session);
    Writer kp;
    kp.varInt(0);
    session.receive(frame(
        data.packet("configuration", "serverbound", "select_known_packs"),
        kp.data));
    (void)drainPackets(session);
    session.receive(frame(
        data.packet("configuration", "serverbound", "finish_configuration"),
        {}));
    for (const auto &pkt : drainPackets(session)) {
      if (pkt.id == chunkId) {
        Reader r(pkt.payload);
        const int cx = r.i32();
        const int cz = r.i32();
        sentChunks.emplace(cx, cz);
      }
    }
    Writer tpAck;
    tpAck.varInt(1);
    session.receive(frame(
        data.packet("play", "serverbound", "accept_teleportation"), tpAck.data));
    (void)drainPackets(session);
  }

  // On join with viewDistance = 4 around (0,0):
  // (4, 0) -> dx=3, dz=0 -> 9 < 16 (YES)
  // (4, 3) -> dx=3, dz=2 -> 13 < 16 (YES)
  // (4, 4) -> dx=3, dz=3 -> 18 < 16 (NO - corner excluded by circular view!)
  require(sentChunks.contains({4, 0}), "chunk (4,0) visible in circular view");
  require(sentChunks.contains({4, 3}), "chunk (4,3) visible in circular view");
  require(!sentChunks.contains({4, 4}),
          "corner chunk (4,4) excluded by circular ChunkTrackingView");

  // Spawn MarkerEntity (clientTrackingRange = 0), a leashed Pig -> Cow holder, and a distant Arrow.
  auto marker = std::make_shared<MarkerEntity>();
  marker->setPos({8.5, 65.0, 8.5});
  world.addEntity(marker);

  auto holder = std::make_shared<Cow>("minecraft:cow");
  holder->setNoAi(true);
  holder->setPos({10.5, 65.0, 8.5});
  world.addEntity(holder);

  auto pig = std::make_shared<Pig>("minecraft:pig");
  pig->setNoAi(true);
  pig->setPos({9.5, 65.0, 8.5});
  pig->attributes().ensure(AttributeId::Scale).setBaseValue(1.25);
  Entity::LeashData leash;
  leash.leashHolder = holder;
  pig->setLeashData(std::move(leash));
  world.addEntity(pig);

  session.broadcastEntities();
  const int addEntityId = data.packet("play", "clientbound", "add_entity");
  const int setEntityLinkId =
      data.packet("play", "clientbound", "set_entity_link");
  const int updateAttrsId =
      data.packet("play", "clientbound", "update_attributes");

  bool sawMarker = false;
  bool sawPig = false;
  bool sawLeashLink = false;
  bool sawPigAttrs = false;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == addEntityId) {
      Reader r(pkt.payload);
      const int eid = r.varInt();
      if (eid == marker->id)
        sawMarker = true;
      if (eid == pig->id)
        sawPig = true;
    } else if (pkt.id == setEntityLinkId) {
      Reader r(pkt.payload);
      const int leashee = r.i32();
      const int holderId = r.i32();
      if (leashee == pig->id && holderId == holder->id)
        sawLeashLink = true;
    } else if (pkt.id == updateAttrsId) {
      Reader r(pkt.payload);
      if (r.varInt() == pig->id)
        sawPigAttrs = true;
    }
  }
  require(!sawMarker, "minecraft:marker MUST NOT be spawned to client");
  require(sawPig, "pig was spawned to client");
  require(sawLeashLink, "initial spawn of leashed entity emitted set_entity_link");
  require(sawPigAttrs, "initial spawn of living entity emitted update_attributes");

  // Also check per-entity tracking distance: viewDistance = 8, Arrow (trackingRange=4 -> 64 blocks)
  // at 80 blocks is NOT tracked, while Zombie (trackingRange=8 -> 128 blocks) at 80 blocks IS tracked.
  World wideWorld;
  for (int cx = 0; cx <= 8; ++cx)
    wideWorld.loadChunk(cx, 0);
  ServerOptions wideOpts;
  wideOpts.spawn = {0.5, 65.0, 0.5};
  wideOpts.viewDistance = 8;
  wideOpts.unlimitedNetwork = true;
  for (int cx = 0; cx <= 8; ++cx)
    wideOpts.chunks.emplace_back(cx, 0);
  Session wideSession(wideWorld, data, wideOpts);
  joinToPlay(wideSession, data, "WideTracker");

  auto farArrow = std::make_shared<Arrow>();
  farArrow->setPos({80.5, 65.0, 0.5});
  wideWorld.addEntity(farArrow);
  auto farZombie = std::make_shared<Zombie>("minecraft:zombie");
  farZombie->setNoAi(true);
  farZombie->setPos({80.5, 65.0, 0.5});
  wideWorld.addEntity(farZombie);

  wideSession.broadcastEntities();
  bool sawFarArrow = false;
  bool sawFarZombie = false;
  for (const auto &pkt : drainPackets(wideSession)) {
    if (pkt.id == addEntityId) {
      Reader r(pkt.payload);
      const int eid = r.varInt();
      if (eid == farArrow->id)
        sawFarArrow = true;
      if (eid == farZombie->id)
        sawFarZombie = true;
    }
  }
  require(!sawFarArrow, "Arrow at 80m (> 4*16=64m) excluded by clientTrackingRange");
  require(sawFarZombie, "Zombie at 80m (<= 8*16=128m) tracked by clientTrackingRange");

  // Unsupported EntityDataSerializer must log & skip instead of disconnecting!
  std::vector<std::string> diags;
  session.diagnostic = [&](std::string_view msg) { diags.emplace_back(msg); };
  auto badPig = std::make_shared<Pig>("minecraft:pig");
  badPig->setNoAi(true);
  badPig->setPos({9.5, 65.0, 9.5});
  badPig->entityData().define(250, static_cast<EntityDataSerializer>(250), 0);
  badPig->entityData().set(250, 1);
  world.addEntity(badPig);
  session.broadcastEntities();
  require(!session.closed(),
          "unsupported EntityDataSerializer did not disconnect session");
  require(!diags.empty(),
          "unsupported EntityDataSerializer logged diagnostic warning");
}

Bytes addCustomClockToConfigBin(const std::filesystem::path &assetsDir) {
  std::ifstream input(assetsDir / "configuration.bin", std::ios::binary);
  require(static_cast<bool>(input), "open configuration.bin");
  Bytes raw((std::istreambuf_iterator<char>(input)), {});
  Reader reader(raw);
  Bytes out;
  auto appendU32 = [&](std::uint32_t v) {
    for (int s = 24; s >= 0; s -= 8)
      out.push_back(static_cast<std::uint8_t>(v >> s));
  };
  bool patched = false;
  while (!reader.empty()) {
    const int len = reader.i32();
    auto payload = reader.raw(static_cast<std::size_t>(len));
    Bytes body(payload.begin(), payload.end());
    Reader scan(body);
    if (scan.varInt() == 7 && !patched) { // registry_data
      if (scan.string() == "minecraft:world_clock") {
        const int oldCount = scan.varInt();
        require(oldCount == 2, "base configuration.bin has 2 world_clocks");
        Writer rebuilt;
        rebuilt.varInt(7);
        rebuilt.string("minecraft:world_clock");
        rebuilt.varInt(3);
        rebuilt.raw(
            std::span<const std::uint8_t>(body).subspan(scan.pos));
        rebuilt.string("custom:lunar_clock");
        rebuilt.bool_(true);
        rebuilt.u8(10); // TAG_Compound
        rebuilt.u8(0);  // TAG_End
        body = std::move(rebuilt.data);
        patched = true;
      }
    }
    appendU32(static_cast<std::uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
  }
  require(patched, "patched world_clock registry_data");
  return out;
}

void testLoginConfigAndCustomClock(const ProtocolData &data,
                                   const std::filesystem::path &assetsDir,
                                   const std::filesystem::path &scratchDir) {
  // 1. Custom 3-entry world_clock registry_data accepted cleanly.
  const auto customDir = scratchDir / "custom-clock-assets";
  std::filesystem::create_directories(customDir);
  for (const auto &entry : std::filesystem::directory_iterator(assetsDir)) {
    if (entry.is_regular_file()) {
      std::filesystem::copy_file(
          entry.path(), customDir / entry.path().filename(),
          std::filesystem::copy_options::overwrite_existing);
    }
  }
  const Bytes patchedBin = addCustomClockToConfigBin(assetsDir);
  {
    std::ofstream out(customDir / "configuration.bin", std::ios::binary);
    out.write(reinterpret_cast<const char *>(patchedBin.data()),
              static_cast<std::streamsize>(patchedBin.size()));
  }
  ProtocolData customData(customDir);
  require(customData.worldClockIds[0] >= 0 && customData.worldClockIds[1] >= 0,
          "custom world_clock registry loaded with 3 entries");

  // 2. Login packet independent simulationDistance + limitedCrafting + spawnPosition,
  //    plus optional Configuration packets accepted without disconnect.
  World world;
  world.loadChunk(0, 0);
  world.rules.limitedCrafting = true;
  world.setWorldSpawn({12, 70, -8});

  ServerOptions opts;
  opts.viewDistance = 4;
  opts.simulationDistance = 7;
  opts.chunks = {{0, 0}};
  Session session(world, data, opts);

  Writer hs;
  hs.varInt(775);
  hs.string("localhost");
  hs.i16(25565);
  hs.varInt(2);
  session.receive(frame(0, hs.data));

  Writer hello;
  hello.string("ConfigTester");
  hello.raw(Uuid{});
  session.receive(frame(0, hello.data));
  (void)drainPackets(session);
  session.receive(frame(3, {}));
  require(session.phase() == Phase::Configuration, "entered Configuration");
  (void)drainPackets(session);

  // Send all optional standard Configuration serverbound packets before select_known_packs!
  {
    Writer w;
    w.string("en_us");
    w.u8(4);
    w.varInt(0);
    w.bool_(true);
    w.u8(0);
    w.varInt(1);
    w.bool_(false);
    w.bool_(true);
    w.varInt(0);
    session.receive(frame(
        data.packet("configuration", "serverbound", "client_information"),
        w.data));
  }
  {
    Writer w;
    w.string("minecraft:test_cookie");
    w.bool_(false);
    session.receive(frame(
        data.packet("configuration", "serverbound", "cookie_response"), w.data));
  }
  {
    Writer w;
    w.raw(Uuid{});
    w.varInt(0);
    session.receive(frame(
        data.packet("configuration", "serverbound", "resource_pack"), w.data));
  }
  session.receive(frame(
      data.packet("configuration", "serverbound", "accept_code_of_conduct"),
      {}));
  {
    Writer w;
    w.string("minecraft:custom_action");
    w.bool_(false);
    session.receive(frame(
        data.packet("configuration", "serverbound", "custom_click_action"),
        w.data));
  }
  {
    Writer w;
    w.i64(12345);
    // Unsolicited keep_alive disconnects per Vanilla 26.1 ServerCommonPacketListenerImpl.handleKeepAlive (S5A-P1-2);
    // pong is accepted without pending challenge.
    session.receive(
        frame(data.packet("configuration", "serverbound", "pong"), w.data));
  }
  {
    Writer w;
    w.string("minecraft:brand");
    w.string("vanilla");
    session.receive(frame(
        data.packet("configuration", "serverbound", "custom_payload"), w.data));
  }
  require(!session.closed() && session.phase() == Phase::Configuration,
          "all optional configuration packets accepted without disconnect");

  Writer kp;
  kp.varInt(0);
  session.receive(frame(
      data.packet("configuration", "serverbound", "select_known_packs"),
      kp.data));
  (void)drainPackets(session);
  session.receive(frame(
      data.packet("configuration", "serverbound", "finish_configuration"), {}));
  require(session.phase() == Phase::Play, "finished transition to Play");

  const int loginPid = data.packet("play", "clientbound", "login");
  const int spawnPosPid =
      data.packet("play", "clientbound", "set_default_spawn_position");
  bool sawLogin = false;
  bool sawSpawnPos = false;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == loginPid) {
      Reader lr(pkt.payload);
      (void)lr.i32();
      (void)lr.bool_();
      const int dims = lr.varInt();
      for (int i = 0; i < dims; ++i)
        (void)lr.string();
      (void)lr.varInt(); // maxPlayers
      const int viewDist = lr.varInt();
      const int simDist = lr.varInt();
      (void)lr.bool_(); // reducedDebugInfo
      (void)lr.bool_(); // showDeathScreen
      const bool limitedCrafting = lr.bool_();
      require(viewDist == 4, "login chunkRadius == 4");
      require(simDist == 7, "login simulationDistance == 7 (independent)");
      require(limitedCrafting, "login limitedCrafting == true from rules");
      sawLogin = true;
    } else if (pkt.id == spawnPosPid) {
      Reader sr(pkt.payload);
      (void)sr.string();
      const Pos p = sr.position();
      require(p == (Pos{12, 70, -8}),
              "set_default_spawn_position carries worldSpawn");
      sawSpawnPos = true;
    }
  }
  require(sawLogin && sawSpawnPos, "verified login and spawn position packets");
}

void testMonotonicInventoryStateId(const ProtocolData &data) {
  World world;
  world.loadChunk(0, 0);
  ServerOptions opts;
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinToPlay(session, data, "StateIdTester");

  // Put a diamond in slot 9 (player menu slot 9) via creative mode.
  session.setGameMode(1);
  Writer cs;
  cs.i16(9);
  cs.varInt(1);
  cs.varInt(data.registry.itemId("minecraft:diamond"));
  cs.varInt(0);
  cs.varInt(0);
  session.receive(frame(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cs.data));
  (void)drainPackets(session);

  const HashedStack diamondHash =
      hashItemStack(data.registry, itemStack(Items::DIAMOND, 1));
  const int setContentPid =
      data.packet("play", "clientbound", "container_set_content");

  auto sendClick = [&](int stateId, int slot,
                       const std::vector<std::pair<int, HashedStack>> &changed,
                       const HashedStack &carried) {
    Writer w;
    w.varInt(0);
    w.varInt(stateId);
    w.i16(static_cast<std::int16_t>(slot));
    w.u8(0);
    w.varInt(0); // PICKUP
    w.varInt(static_cast<int>(changed.size()));
    for (const auto &[s, h] : changed) {
      w.i16(static_cast<std::int16_t>(s));
      writeHashedStack(w, h);
    }
    writeHashedStack(w, carried);
    session.receive(
        frame(data.packet("play", "serverbound", "container_click"), w.data));
  };

  // 1. Click with matching stateId=0 & matching hash -> no resync.
  sendClick(0, 9, {{9, HashedStack{}}}, diamondHash);
  for (const auto &pkt : drainPackets(session)) {
    require(pkt.id != setContentPid, "matching stateId=0 does not resync");
  }

  // 2. Click with wrong hash -> triggers resync with stateId=1.
  HashedStack badHash = diamondHash;
  badHash.count = 64;
  sendClick(0, 9, {{9, badHash}}, HashedStack{});
  int resyncState1 = -1;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == setContentPid) {
      Reader r(pkt.payload);
      require(r.varInt() == 0, "resync cid == 0");
      resyncState1 = r.varInt();
    }
  }
  require(resyncState1 == 1, "first player inventory resync bumps stateId to 1");

  // 3. Click with stale stateId=0 -> triggers resync with stateId=2!
  sendClick(0, 9, {{9, HashedStack{}}}, diamondHash);
  int resyncState2 = -1;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == setContentPid) {
      Reader r(pkt.payload);
      require(r.varInt() == 0, "resync cid == 0");
      resyncState2 = r.varInt();
    }
  }
  require(resyncState2 == 2, "stale stateId=0 bumps stateId monotonically to 2");

  // 4. Click with matching stateId=2 & matching hash -> NO resync!
  sendClick(2, 9, {{9, diamondHash}}, HashedStack{});
  for (const auto &pkt : drainPackets(session)) {
    require(pkt.id != setContentPid, "matching stateId=2 does not resync");
  }
}

void testDamageBroadcast(const ProtocolData &data) {
  World world;
  loadFloor(world, 0, 0, 0, 0);
  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinToPlay(session, data, "DamageTester");
  auto player = session.playerEntity();
  require(player != nullptr, "damage test player");
  const int pid = data.packet("play", "clientbound", "damage_event");
  auto events = [&] {
    auto frames = drainPackets(session);
    std::erase_if(frames, [pid](const auto &pkt) { return pkt.id != pid; });
    return frames;
  };
  world.observers().damageEventObserver = [&](int id, const DamageSource &src) {
    session.sendDamageEvent(id, src);
  };
  auto mob = std::make_shared<Enderman>();
  mob->setNoAi(true);
  mob->setPersistenceRequired();
  mob->setPos({6.5, 64.0, 4.5});
  world.addEntity(mob);
  session.sendDamageEvent(mob->id, DamageSource::fromKind(DamageKind::Drown));
  require(events().empty(), "untracked victim must not be broadcast");
  session.broadcastEntities();
  (void)drainPackets(session);
  session.sendHurtAnimation(mob->id, 45.0f);
  for (const auto &pkt : drainPackets(session))
    require(pkt.id != data.packet("play", "clientbound", "hurt_animation"),
            "other entities never tilt the viewer's camera");
  world.setBlock({6, 64, 4}, Blocks::WATER.defaultState(), 18);
  const auto hp = mob->health();
  world.tick();
  auto hits = events();
  require(mob->health() < hp && hits.size() == 1, "Enderman water damage");
  Reader r(hits.front().payload);
  require(r.varInt() == mob->id && r.varInt() == *damageTypeRegistryId("drown") &&
              r.varInt() == 0 && r.varInt() == 0 && !r.bool_() && r.empty(),
          "drown event has no owner, direct entity or position");
  mob->hurtServer(world, DamageSource::fromKind(DamageKind::Drown), 1.0f);
  mob->hurtServer(world, DamageSource::fromKind(DamageKind::Drown), 2.0f);
  require(events().empty(), "cooldown and excess damage do not replay events");

  auto src = DamageSource::fromKind(DamageKind::Projectile, player.get(), mob.get());
  src.explicitType = "minecraft:trident";
  session.sendDamageEvent(player->id, src);
  hits = events();
  require(hits.size() == 1, "self receives damage without tracking self");
  Reader shot(hits.front().payload);
  require(shot.varInt() == player->id &&
              shot.varInt() == *damageTypeRegistryId("trident") &&
              shot.varInt() == player->id + 1 && shot.varInt() == mob->id + 1 &&
              !shot.bool_() && shot.empty(), "owner and direct source order");
  auto bed = DamageSource::fromKind(DamageKind::Explosion, nullptr, nullptr,
                                    Vec3{2.5, 65.0, 3.5});
  bed.explicitType = "bad_respawn_point";
  session.sendDamageEvent(player->id, bed);
  hits = events();
  require(hits.size() == 1, "position-only damage");
  Reader blast(hits.front().payload);
  require(blast.varInt() == player->id &&
              blast.varInt() == *damageTypeRegistryId("bad_respawn_point") &&
              blast.varInt() == 0 && blast.varInt() == 0 && blast.bool_() &&
              blast.f64() == 2.5 && blast.f64() == 65.0 && blast.f64() == 3.5 &&
              blast.empty(), "raw damage position");
  auto victim = std::make_shared<Zombie>("minecraft:zombie");
  victim->setPos({7.5, 64, 5.5});
  world.addEntity(victim);
  session.broadcastEntities();
  (void)drainPackets(session);
  require(victim->hurtServer(world, DamageSource::fromKind(
              DamageKind::PlayerAttack, player.get()), 1000.0f),
          "lethal player attack accepted");
  hits = events();
  require(hits.size() == 1, "lethal hit still broadcasts once");
  Reader melee(hits.front().payload);
  require(melee.varInt() == victim->id &&
              melee.varInt() == *damageTypeRegistryId("player_attack") &&
              melee.varInt() == player->id + 1 && melee.varInt() == player->id + 1 &&
              !melee.bool_() && melee.empty(), "melee source is the player");
  world.observers().damageEventObserver = {};
}

void testPushedMinecart(const ProtocolData &data, BlockState side) {
  World world;
  loadFloor(world, 0, 0, 0, 0);
  ServerOptions opts;
  opts.spawn = {6.5, 64.0, 6.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinToPlay(session, data, "CartBuilder");
  session.setGameMode(1);

  const Pos piston{5, 66, 9}, rail{6, 66, 9}, target{7, 66, 9};
  world.setBlock(piston, Blocks::PISTON.defaultState().with("facing", "east"), 3);
  for (int x : {6, 7}) {
    world.setBlock({x, 65, 9}, Blocks::HOPPER.defaultState(), 3);
    world.setBlock({x, 66, 10}, Blocks::SOUL_SAND.defaultState(), 3);
  }
  world.setBlock(rail, Blocks::RAIL.defaultState(), 3);
  world.setBlock(target, side, 3);
  const Vec3 start{6.5, 66.0625, 9.5};
  std::shared_ptr<MinecartHopper> inventory;
  if (!side.isAir())
    inventory = std::make_shared<MinecartHopper>(world, start);
  std::shared_ptr<Minecart> cart =
      inventory ? inventory : std::make_shared<Minecart>(world, start);
  world.addEntity(cart);
  world.setBlock(rail, Blocks::AIR.defaultState(), 3);
  for (int i = 0; i < 5; ++i)
    world.tick();
  auto hold = [&](const char *id) {
    Writer w;
    w.i16(36);
    writeItemStack(w, data.registry, itemStack(id, 1));
    session.receive(frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
                          w.data));
  };
  int sequence = 0;
  auto clickNorth = [&](Pos pos, float z = 0.0f) {
    Writer w;
    w.varInt(0);
    w.position(pos);
    w.varInt(static_cast<int>(Direction::North));
    w.f32(0.5f);
    w.f32(0.5f);
    w.f32(z);
    w.bool_(false);
    w.bool_(false);
    w.varInt(++sequence);
    session.receive(frame(data.packet("play", "serverbound", "use_item_on"), w.data));
  };
  hold("minecraft:oak_button");
  clickNorth(piston);
  clickNorth({5, 66, 8}, 0.875f);
  for (int i = 0; i < 40; ++i)
    world.tick();
  const double overlap = cart->boundingBox().maxX - target.x;
  require(world.getBlock(piston).getView("extended") == "false",
          "button pulse retracted piston");
  // 26.1: the 0.27 base correction crosses the next cell by 0.98F - 0.98
  // with air or soul sand. A full block clips the cart exactly at x=7.
  const bool crosses = side.isAir() || side.is(Blocks::SOUL_SAND);
  require(crosses ? std::abs(overlap - (double(0.98f) - 0.98)) < 1.0e-13
                  : overlap == 0.0,
          "piston base correction respects the adjacent collision shape");
  if (inventory) {
    inventory->setContainerItem(0, itemStack(Items::STONE, 16));
    for (int i = 0; i < 144; ++i)
      world.tick();
    auto stones = [&](int x) {
      auto hopper = hopperEntityAt(world, {x, 65, 9});
      require(hopper != nullptr, "hopper under cart");
      int count = 0;
      for (int slot = 0; slot < hopper->containerSize(); ++slot) {
        const auto &stack = hopper->getItem(slot);
        if (stack.is(Items::STONE))
          count += stack.count;
      }
      return count;
    };
    require(stones(6) == (crosses ? 8 : 16) && stones(7) == (crosses ? 8 : 0) &&
                inventory->isContainerEmpty(),
            "hopper container searches use the exact cart bounds");
    return;
  }
  hold("minecraft:soul_sand");
  clickNorth({7, 66, 10});
  require(world.getBlock(target).is(Blocks::SOUL_SAND),
          "place soul sand beside the pushed minecart");
  world.setBlock(target, Blocks::AIR.defaultState(), 3);
  const Vec3 before = cart->position;
  cart->setPos(6.511, 66.0, 9.5);
  world.synchronizeEntityAfterMove(*cart, before);
  clickNorth({7, 66, 10});
  require(world.getBlock(target).isAir(), "real minecart overlap still blocks placement");
}

void testSyncHelpersSpectatePlacementAndAntiflight(const ProtocolData &data) {
  World world;
  loadFloor(world, -1, 1, -1, 1);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  opts.commandPermissionLevel = 2;
  Session session(world, data, opts);
  joinToPlay(session, data, "SyncTester");
  auto sp = session.playerEntity();
  require(sp != nullptr, "playerEntity exists");

  // 1. sendStopSound, sendDirtyAttributes, session.tick() flush, sendDamageEvent,
  //    sendSetCamera, sendBossEventRaw, sendSetEntityLink.
  auto mob = std::make_shared<Zombie>("minecraft:zombie");
  mob->setNoAi(true);
  mob->setPos({6.5, 64.0, 4.5});
  world.addEntity(mob);
  session.broadcastEntities();
  (void)drainPackets(session);
  (void)encodeDirtyLivingAttributes(*mob, data);
  mob->attributes().ensure(AttributeId::MaxHealth).setBaseValue(42.0);
  session.sendDirtyAttributes(*mob);

  (void)encodeDirtyLivingAttributes(*sp, data);
  sp->attributes().ensure(AttributeId::Scale).setBaseValue(1.5);
  session.tick(); // should flush player's dirty Scale attribute!

  session.sendStopSound("minecraft:entity.zombie.ambient",
                        static_cast<std::uint8_t>(SoundSource::Hostile));
  session.sendDamageEvent(mob->id, *damageTypeRegistryId("minecraft:player_attack"),
                          sp->id, sp->id, sp->position);
  session.sendSetCamera(mob->id);
  Uuid bossUuid{};
  bossUuid[0] = 0xAB;
  session.sendBossEventRaw(encodeBossEventAdd(
      bossUuid, nbt::Tag::makeString("Boss"), 0.75f, BossBarColor::Purple,
      BossBarOverlay::Progress, false, false, false, data));
  session.sendSetEntityLink(mob->id, sp->id);

  const int updateAttrPid = data.packet("play", "clientbound", "update_attributes");
  const int stopSoundPid = data.packet("play", "clientbound", "stop_sound");
  const int damageEventPid = data.packet("play", "clientbound", "damage_event");
  const int setCameraPid = data.packet("play", "clientbound", "set_camera");
  const int bossEventPid = data.packet("play", "clientbound", "boss_event");
  const int entityLinkPid = data.packet("play", "clientbound", "set_entity_link");

  bool sawMobDirtyAttr = false, sawPlayerDirtyAttr = false, sawStopSound = false,
       sawDamageEvent = false, sawSetCamera = false, sawBossEvent = false,
       sawEntityLink = false;
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == updateAttrPid) {
      Reader r(pkt.payload);
      const int eid = r.varInt();
      if (eid == mob->id)
        sawMobDirtyAttr = true;
      if (eid == sp->id)
        sawPlayerDirtyAttr = true;
    } else if (pkt.id == stopSoundPid) {
      Reader r(pkt.payload);
      require(r.u8() == 0x03, "stop_sound flags == source | sound");
      require(r.varInt() == static_cast<int>(SoundSource::Hostile),
              "stop_sound source");
      require(r.string() == "minecraft:entity.zombie.ambient", "stop_sound id");
      sawStopSound = true;
    } else if (pkt.id == damageEventPid) {
      Reader r(pkt.payload);
      require(r.varInt() == mob->id, "damage_event entityId");
      sawDamageEvent = true;
    } else if (pkt.id == setCameraPid) {
      Reader r(pkt.payload);
      require(r.varInt() == mob->id, "set_camera entityId");
      sawSetCamera = true;
    } else if (pkt.id == bossEventPid) {
      sawBossEvent = true;
    } else if (pkt.id == entityLinkPid) {
      Reader r(pkt.payload);
      if (r.i32() == mob->id && r.i32() == sp->id)
        sawEntityLink = true;
    }
  }
  require(sawMobDirtyAttr && sawPlayerDirtyAttr && sawStopSound &&
              sawDamageEvent && sawSetCamera && sawBossEvent && sawEntityLink,
          "all new Session sync helper packets emitted with valid wire payloads");

  // Second tick without further attribute changes must NOT re-emit player's Scale attribute.
  session.tick();
  for (const auto &pkt : drainPackets(session)) {
    if (pkt.id == updateAttrPid) {
      Reader r(pkt.payload);
      require(r.varInt() != sp->id, "dirty player attribute cleared after tick");
    }
  }

  // 2. Spectator teleport_to_entity
  mob->setPos({12.5, 64.0, 10.5});
  const Uuid mobUuid = uuidFromWords(mob->uuid);
  // Ignored in Creative mode:
  {
    Writer w;
    w.raw(mobUuid);
    session.receive(frame(
        data.packet("play", "serverbound", "teleport_to_entity"), w.data));
  }
  require((sp->position - Vec3{4.5, 64.0, 4.5}).lengthSqr() < 1e-6,
          "teleport_to_entity ignored outside spectator mode");

  session.setGameMode(3); // Spectator
  (void)drainPackets(session);
  {
    Writer w;
    w.raw(mobUuid);
    session.receive(frame(
        data.packet("play", "serverbound", "teleport_to_entity"), w.data));
  }
  require((sp->position - mob->position).lengthSqr() < 1e-6,
          "teleport_to_entity teleported spectator to target entity");
  {
    Writer ack;
    ack.varInt(2); // pendingTeleportId_ was bumped by teleportPlayer
    session.receive(frame(
        data.packet("play", "serverbound", "accept_teleportation"), ack.data));
  }
  session.setGameMode(1);
  sendMovePosRot(session, data, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true);
  (void)drainPackets(session);

  // 3. set_command_minecart
  auto cart = std::make_shared<MinecartCommandBlock>(world, Vec3{5.5, 64.0, 5.5});
  world.addEntity(cart);
  {
    Writer w;
    w.varInt(cart->id);
    w.string("say minecart");
    w.bool_(false);
    session.receive(frame(
        data.packet("play", "serverbound", "set_command_minecart"), w.data));
  }
  require(cart->command == "say minecart" && !cart->trackOutput,
          "set_command_minecart updated command block minecart");

  // 4. Block placement collision against other living/player entities.
  Writer cs;
  cs.i16(36);
  cs.varInt(10);
  cs.varInt(data.registry.itemId("minecraft:stone"));
  cs.varInt(0);
  cs.varInt(0);
  session.receive(frame(
      data.packet("play", "serverbound", "set_creative_mode_slot"), cs.data));

  // Place stone on top of {6, 63, 4} -> target {6, 64, 4} where mob (wait: mob moved to 12.5, 64, 10.5!)
  // Move mob to {6.5, 64.0, 4.5} so {6, 64, 4} intersects mob.
  mob->setPos({6.5, 64.0, 4.5});
  {
    Writer u;
    u.varInt(0);
    u.position({6, 63, 4});
    u.varInt(static_cast<int>(Direction::Up));
    u.f32(0.5f);
    u.f32(1.0f);
    u.f32(0.5f);
    u.bool_(false);
    u.bool_(false);
    u.varInt(1);
    session.receive(
        frame(data.packet("play", "serverbound", "use_item_on"), u.data));
  }
  require(world.getBlock({6, 64, 4}).isAir(),
          "cannot place solid block intersecting another living entity");

  // 5. Movement horizontalCollision bit, playerMovementCheck gamerule, and anti-flight > 80 ticks.
  session.setGameMode(0); // Survival
  sendMovePosRot(session, data, {4.5, 64.0, 4.5}, 0.0f, 0.0f, true, true);
  require(sp->horizontalCollision, "movement packet horizontalCollision bit applied");

  // playerMovementCheck = false allows fast move without setback teleport:
  world.rules.playerMovementCheck = false;
  sendMovePosRot(session, data, {20.5, 64.0, 4.5}, 0.0f, 0.0f, true, false);
  require(std::abs(sp->position.x - 20.5) < 1e-6,
          "playerMovementCheck=false skips speed setback");
  world.rules.playerMovementCheck = true;

  // Anti-flight hover in survival (> 80 ticks) kicks player!
  sendMovePosRot(session, data, {20.5, 70.0, 4.5}, 0.0f, 0.0f, false, false);
  for (int t = 0; t < 80; ++t) {
    session.tick();
    require(!session.closed(), "survival hover <= 80 ticks not kicked yet");
  }
  session.tick(); // tick 81 -> > 80!
  require(session.closed(), "survival hover > 80 ticks kicked for flying");
}

void testBatch3SessionSyncFixes(const ProtocolData &data) {
  const int playerPosId = data.packet("play", "clientbound", "player_position");
  const int respawnId = data.packet("play", "clientbound", "respawn");
  const int setDefaultSpawnId =
      data.packet("play", "clientbound", "set_default_spawn_position");
  const int chunkBatchStartId =
      data.packet("play", "clientbound", "chunk_batch_start");
  const int chunkPacketId =
      data.packet("play", "clientbound", "level_chunk_with_light");
  const int addEntityId = data.packet("play", "clientbound", "add_entity");
  const int removeEntitiesId =
      data.packet("play", "clientbound", "remove_entities");

  // 1. S5A-P1-7 & S5A-P1-8: firstGood/deltaPackets movement check, creative=100 limit,
  // finite coordinate clamping (no disconnect), awaiting teleport rotation + >20-tick resend.
  {
    World world;
    loadFloor(world, -1, 2, -1, 2, 63);
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 4.5};
    opts.chunks = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    opts.playerId = 7101;
    opts.spawnPlayerEntity = true;
    Session session(world, data, opts);
    joinToPlay(session, data, "SpeedChecker");
    session.setGameMode(1); // Creative
    session.tick();
    (void)drainPackets(session);

    // Creative mode gets 100.0 limit (NOT 300.0): dx=15 (distSq=225 > 100) triggers rollback!
    sendMovePosRot(session, data, {19.5, 64.0, 4.5}, 0.0f, 0.0f, true);
    int pendingTpId = -1;
    for (const auto &p : drainPackets(session)) {
      if (p.id == playerPosId) {
        Reader r(p.payload);
        pendingTpId = r.varInt();
      }
    }
    require(pendingTpId > 0,
            "S5A-P1-7: creative speed > 100.0 in 1 packet triggers rollback");

    // S5A-P1-8: while awaiting teleport ack, pure rotation updates yaw/pitch;
    // after > 20 ticks without ack, movement packet resends teleport with new id.
    {
      Writer rot;
      rot.f32(123.0f);
      rot.f32(-15.0f);
      rot.u8(1);
      session.receive(frame(
          data.packet("play", "serverbound", "move_player_rot"), rot.data));
      require(std::abs(session.playerEntity()->yaw - 123.0f) < 1e-3f &&
                  std::abs(session.playerEntity()->pitch - (-15.0f)) < 1e-3f,
              "S5A-P1-8: rotation updates allowed while awaiting teleport");
    }
    for (int t = 0; t < 21; ++t)
      session.tick();
    (void)drainPackets(session);
    sendMovePosRot(session, data, {5.5, 64.0, 4.5}, 123.0f, -15.0f, true);
    int resentTpId = -1;
    for (const auto &p : drainPackets(session)) {
      if (p.id == playerPosId) {
        Reader r(p.payload);
        resentTpId = r.varInt();
      }
    }
    require(resentTpId > pendingTpId,
            "S5A-P1-8: pending teleport resent after > 20 ticks without ack");
    {
      Writer ack;
      ack.varInt(resentTpId);
      session.receive(frame(
          data.packet("play", "serverbound", "accept_teleportation"), ack.data));
      (void)drainPackets(session);
    }

    // Multi-packet burst in one tick: 2 packets -> deltaPackets=2 -> allows distSq up to 200.
    session.tick();
    (void)drainPackets(session);
    sendMovePosRot(session, data, {11.5, 64.0, 4.5}, 0.0f, 0.0f, true); // dx=7 (49 <= 100)
    sendMovePosRot(session, data, {16.5, 64.0, 4.5}, 0.0f, 0.0f, true); // dx from firstGood=12 (144 <= 200)
    require(std::abs(session.playerEntity()->position.x - 16.5) < 1e-6,
            "S5A-P1-7: 2-packet burst scales speed limit by deltaPackets");

    // Finite large coordinate clamped instead of disconnecting; NaN still disconnects.
    sendMovePosRot(session, data, {40000000.0, 64.0, 4.5}, 0.0f, 0.0f, true);
    require(!session.closed(),
            "S5A-P1-7: finite out-of-range coordinate is clamped, not disconnected");
    sendMovePosRot(session, data,
                   {std::numeric_limits<double>::quiet_NaN(), 64.0, 4.5}, 0.0f,
                   0.0f, true);
    require(session.closed(), "S5A-P1-7: NaN movement still disconnects");
  }

  // 2. S5A-P1-10: PlayerChunkSender fractional batchQuota + pipelining (1 -> 10 unacked batches).
  {
    World world;
    ServerOptions opts;
    opts.spawn = {8.5, 64.0, 8.5};
    opts.viewDistance = 4;
    opts.playerId = 7102;
    for (int cx = -2; cx <= 2; ++cx) {
      for (int cz = -2; cz <= 2; ++cz) {
        world.loadChunk(cx, cz);
        opts.chunks.emplace_back(cx, cz);
      }
    }
    Session session(world, data, opts);
    joinToPlay(session, data, "ChunkPipeliner");

    // Before first chunk_batch_received ack, maxUnacked=1 -> tick sends 0 chunks.
    session.tick();
    int chunksBeforeAck = 0;
    for (const auto &p : drainPackets(session))
      if (p.id == chunkPacketId)
        ++chunksBeforeAck;
    require(chunksBeforeAck == 0,
            "S5A-P1-10: blocked until first chunk_batch_received ack");

    // Ack with fractional rate 0.5f: maxUnacked becomes 10, batchQuota resets to 1.0f.
    Writer ack;
    ack.f32(0.5f);
    session.receive(frame(
        data.packet("play", "serverbound", "chunk_batch_received"), ack.data));

    auto tickChunks = [&]() {
      session.tick();
      int cnt = 0;
      for (const auto &p : drainPackets(session))
        if (p.id == chunkPacketId)
          ++cnt;
      return cnt;
    };
    require(tickChunks() == 1, "S5A-P1-10: tick 1 after 0.5f ack sends 1 chunk");
    require(tickChunks() == 0, "S5A-P1-10: tick 2 accumulates 0.5f (< 1.0) -> 0 chunks");
    require(tickChunks() == 1,
            "S5A-P1-10: tick 3 accumulates 1.0f and pipelines 2nd batch without ack");
    // Ensure chunkBatchStartId was used (suppress unused warning).
    (void)chunkBatchStartId;
  }

  // 3. S5A-P1-11: spectator visibility per viewer + camera-is-self check.
  {
    World world;
    loadFloor(world, 0, 0, 0, 0, 63);
    std::vector<Session *> peers;
    auto peerProvider = [&]() { return peers; };

    ServerOptions oA;
    oA.spawn = {4.5, 64.0, 4.5};
    oA.chunks = {{0, 0}};
    oA.playerId = 7111;
    oA.spawnPlayerEntity = true;
    oA.peerSessions = peerProvider;

    ServerOptions oB = oA;
    oB.spawn = {6.5, 64.0, 4.5};
    oB.playerId = 7112;

    Session viewer(world, data, oA);
    Session target(world, data, oB);
    peers = {&viewer, &target};
    joinToPlay(viewer, data, "SpecViewer");
    joinToPlay(target, data, "SpecTarget");
    viewer.setGameMode(0); // Survival
    target.setGameMode(3); // Spectator
    viewer.broadcastEntities();
    (void)drainPackets(viewer);

    // Non-spectator viewer must NOT see spectator target.
    viewer.broadcastEntities();
    bool sawSpawnForSurvival = false;
    for (const auto &p : drainPackets(viewer)) {
      if (p.id == addEntityId) {
        Reader r(p.payload);
        if (r.varInt() == 7112)
          sawSpawnForSurvival = true;
      }
    }
    require(!sawSpawnForSurvival,
            "S5A-P1-11: non-spectator viewer must not see spectator target");

    // Spectator viewer DOES see spectator target whose camera is self.
    viewer.setGameMode(3);
    (void)drainPackets(viewer);
    viewer.broadcastEntities();
    bool sawSpawnForSpectator = false;
    for (const auto &p : drainPackets(viewer)) {
      if (p.id == addEntityId) {
        Reader r(p.payload);
        if (r.varInt() == 7112)
          sawSpawnForSpectator = true;
      }
    }
    require(sawSpawnForSpectator,
            "S5A-P1-11: spectator viewer sees spectator target with camera==self");

    // When target spectates another entity (camera != self), spectator viewer hides target!
    target.sendSetCamera(99999);
    viewer.broadcastEntities();
    bool sawRemoveWhenSpectatingOther = false;
    for (const auto &p : drainPackets(viewer)) {
      if (p.id == removeEntitiesId) {
        Reader r(p.payload);
        const int n = r.varInt();
        for (int i = 0; i < n; ++i)
          if (r.varInt() == 7112)
            sawRemoveWhenSpectatingOther = true;
      }
    }
    require(sawRemoveWhenSpectatingOther,
            "S5A-P1-11: spectator target viewing non-self camera hidden from spectator viewer");
  }

  // 4. S5A-P1-13, S5B-P1-11 & S5A-P1-14: world border, spawn protection,
  // GameMasterBlock break permission, and spectator useItemOn gating.
  {
    World world;
    loadFloor(world, -1, 1, -1, 1, 63);
    world.setWorldSpawn({0, 64, 0});
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(12.0); // [-6, 6)

    world.setBlock({1, 64, 0}, Blocks::DIRT.defaultState(), 2);           // inside spawn protection
    world.setBlock({5, 64, 0}, Blocks::COMMAND_BLOCK.defaultState(), 2);  // outside spawn prot, inside border
    world.setBlock({7, 64, 0}, Blocks::DIRT.defaultState(), 2);           // outside border
    world.setBlock({4, 64, 2},
                   Blocks::LEVER.defaultState().with("face", "floor"), 2); // outside spawn prot
    world.setBlock({4, 64, 3}, Blocks::CHEST.defaultState(), 2);          // outside spawn prot

    bool hasOps = true;
    bool isOp = false;
    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 0.5};
    opts.chunks = {{-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {0, 1}, {1, 1}};
    opts.playerId = 7120;
    opts.spawnPlayerEntity = true;
    opts.commandPermissionLevel = 0;
    opts.spawnProtectionRadius = 2;
    opts.hasOperators = [&]() { return hasOps; };
    opts.isOperatorSession = [&](const Session &) { return isOp; };

    Session session(world, data, opts);
    joinToPlay(session, data, "GuardTester");
    session.setGameMode(1); // Creative, perm 0
    (void)drainPackets(session);

    auto sendBreak = [&](Pos p, int seq) {
      Writer a;
      a.varInt(0);
      a.position(p);
      a.u8(1);
      a.varInt(seq);
      session.receive(
          frame(data.packet("play", "serverbound", "player_action"), a.data));
    };
    auto sendUse = [&](Pos p, int seq) {
      Writer u;
      u.varInt(0);
      u.position(p);
      u.varInt(1);
      u.f32(0.5f);
      u.f32(0.5f);
      u.f32(0.5f);
      u.bool_(false);
      u.bool_(false);
      u.varInt(seq);
      session.receive(
          frame(data.packet("play", "serverbound", "use_item_on"), u.data));
    };

    // Outside world border -> blocked.
    sendBreak({7, 64, 0}, 1);
    require(world.getBlock({7, 64, 0}).is(Blocks::DIRT),
            "S5A-P1-13: cannot break block outside world border");

    // Inside spawn protection for non-OP -> blocked; OP -> allowed.
    sendBreak({1, 64, 0}, 2);
    require(world.getBlock({1, 64, 0}).is(Blocks::DIRT),
            "S5A-P1-13: non-OP cannot break block inside spawn protection");
    isOp = true;
    sendBreak({1, 64, 0}, 3);
    require(world.getBlock({1, 64, 0}).isAir(),
            "S5A-P1-13: OP can break block inside spawn protection");

    // GameMasterBlock: non-OP creative cannot break command_block; OP creative can.
    sendBreak({5, 64, 0}, 4);
    require(world.getBlock({5, 64, 0}).is(Blocks::COMMAND_BLOCK),
            "S5B-P1-11: perm 0 creative cannot break command_block");
    session.setCommandPermissionLevel(2);
    sendBreak({5, 64, 0}, 5);
    require(world.getBlock({5, 64, 0}).isAir(),
            "S5B-P1-11: perm 2 creative can break command_block");

    // S5A-P1-14: Spectator cannot toggle lever, but CAN open chest!
    session.setGameMode(3);
    (void)drainPackets(session);
    sendUse({4, 64, 2}, 6);
    require(world.getBlock({4, 64, 2}).getView("powered") == "false",
            "S5A-P1-14: spectator useItemOn must not toggle lever");
    sendUse({4, 64, 3}, 7);
    require(session.openContainerId() > 0,
            "S5A-P1-14: spectator useItemOn opens container menu (chest)");
  }

  // 5. S5A-P1-17 + Hardcore Respawn: lastDeathLocation, worldSpawn in set_default_spawn_position,
  // dataToKeep from respawn reason (0 death / 3 End exit), and hardcore spectator switch.
  {
    World world;
    loadFloor(world, 0, 1, 0, 1, 63);
    world.setWorldSpawn({12, 64, 14});
    world.setWorldSpawnRotation(90.0f, 5.0f);
    world.rules.keepInventory = true; // Must NOT force dataToKeep=1 on death!

    ServerOptions opts;
    opts.spawn = {4.5, 64.0, 4.5};
    opts.chunks = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    opts.playerId = 7130;
    opts.spawnPlayerEntity = true;
    opts.hardcore = true;

    Session session(world, data, opts);
    // Verify hardcore bit in initial login packet.
    {
      Writer hs;
      hs.varInt(775);
      hs.string("localhost");
      hs.i16(25565);
      hs.varInt(2);
      session.receive(frame(0, hs.data));
      Writer hello;
      hello.string("HardcoreHero");
      hello.raw(Uuid{});
      session.receive(frame(0, hello.data));
      (void)drainPackets(session);
      session.receive(frame(3, {}));
      (void)drainPackets(session);
      Writer kp;
      kp.varInt(0);
      session.receive(frame(
          data.packet("configuration", "serverbound", "select_known_packs"),
          kp.data));
      (void)drainPackets(session);
      session.receive(frame(
          data.packet("configuration", "serverbound", "finish_configuration"),
          {}));
      const int loginId = data.packet("play", "clientbound", "login");
      bool sawHardcoreLogin = false;
      for (const auto &p : drainPackets(session)) {
        if (p.id == loginId) {
          Reader r(p.payload);
          (void)r.i32();
          sawHardcoreLogin = r.bool_();
        }
      }
      require(sawHardcoreLogin, "Hardcore flag sent in play/login packet");
      Writer tp;
      tp.varInt(1);
      session.receive(frame(
          data.packet("play", "serverbound", "accept_teleportation"), tp.data));
      (void)drainPackets(session);
    }

    session.setGameMode(0);
    auto sp = session.playerEntity();
    sp->setPos({6.5, 64.0, 7.5});
    sp->respawnPos = Pos{3, 64, 3};
    sp->respawnForced = true;
    DamageSource lethal;
    lethal.kind = DamageKind::GenericKill;
    lethal.bypassesInvulnerability = true;
    require(sp->hurtServer(world, lethal, 100.0f), "hardcore player killed");
    (void)drainPackets(session);

    Writer cc;
    cc.varInt(0); // PERFORM_RESPAWN
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
    const auto respawnPkts = drainPackets(session);
    bool verifiedRespawn = false;
    bool verifiedWorldSpawn = false;
    for (const auto &p : respawnPkts) {
      if (p.id == respawnId) {
        Reader r(p.payload);
        (void)r.varInt();  // dimType
        (void)r.string();  // dimId
        (void)r.i64();     // hashedSeed
        (void)r.u8();      // gameMode
        (void)r.u8();      // prevGameMode
        (void)r.bool_();   // isDebug
        (void)r.bool_();   // isFlat
        const bool hasDeath = r.bool_();
        require(hasDeath, "S5A-P1-17: respawn includes lastDeathLocation");
        const std::string deathDim = r.string();
        const Pos deathPos = r.position();
        require(deathDim == "minecraft:overworld" &&
                    deathPos == Pos{6, 64, 7},
                "S5A-P1-17: lastDeathLocation matches death coords");
        (void)r.varInt();  // portalCooldown
        (void)r.varInt();  // seaLevel
        const std::uint8_t keepData = r.u8();
        require(keepData == 0,
                "S5A-P1-17: death respawn sets dataToKeep=0 regardless of keepInventory");
        verifiedRespawn = true;
      } else if (p.id == setDefaultSpawnId) {
        Reader r(p.payload);
        const std::string dim = r.string();
        const Pos wsPos = r.position();
        const float wsYaw = r.f32();
        const float wsPitch = r.f32();
        require(dim == "minecraft:overworld" && wsPos == Pos{12, 64, 14} &&
                    std::abs(wsYaw - 90.0f) < 1e-4f &&
                    std::abs(wsPitch - 5.0f) < 1e-4f,
                "S5A-P1-17: set_default_spawn_position sends worldSpawn, not personal respawn pos");
        verifiedWorldSpawn = true;
      }
    }
    require(verifiedRespawn && verifiedWorldSpawn,
            "S5A-P1-17: verified respawn and set_default_spawn_position packets");
    require(session.gameMode() == 3 && sp->isSpectator(),
            "Hardcore death respawn switches player to Spectator");
    require(!world.rules.spectatorsGenerateChunks,
            "Hardcore death respawn disables spectatorsGenerateChunks gamerule");

    // End exit respawn (wonGame=true) sends dataToKeep=3 (KEEP_ALL_DATA).
    sp->wonGame = true;
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
    bool verifiedEndExitKeep = false;
    for (const auto &p : drainPackets(session)) {
      if (p.id == respawnId) {
        Reader r(p.payload);
        (void)r.varInt();
        (void)r.string();
        (void)r.i64();
        (void)r.u8();
        (void)r.u8();
        (void)r.bool_();
        (void)r.bool_();
        if (r.bool_()) {
          (void)r.string();
          (void)r.position();
        }
        (void)r.varInt();
        (void)r.varInt();
        require(r.u8() == 3,
                "S5A-P1-17: End exit respawn sets dataToKeep=3");
        verifiedEndExitKeep = true;
      }
    }
    require(verifiedEndExitKeep, "S5A-P1-17: End exit respawn packet verified");
  }

  // 4. F2-R5: /weather clear|rain|thunder without duration returns -1 with
  //    !hadFailure and broadcast=true; Session::handleCommand must NOT treat it
  //    as unknown/failed and MUST broadcast to operators.
  {
    World world(overworldDimensionType(), 100000, "minecraft:overworld");
    world.loadChunk(0, 0);
    command::Dispatcher dispatcher;
    command::registerWeatherCommand(dispatcher);
    command::Context cmdCtx;
    cmdCtx.world = &world;

    ServerOptions opts;
    opts.spawn = {8.5, 65.0, 8.5};
    opts.chunks = {{0, 0}};
    opts.playerId = 7160;
    opts.spawnPlayerEntity = true;
    opts.commandPermissionLevel = 2;
    std::vector<std::string> broadcastedKeys;
    opts.onCommandBroadcast = [&](std::string_view,
                                  const command::Message &msg) {
      broadcastedKeys.push_back(msg.key);
    };

    Session session(world, data, opts);
    session.attachCommands(&dispatcher, &cmdCtx);
    joinToPlay(session, data, "WeatherOp");
    (void)drainPackets(session);

    auto sendChatCmd = [&](std::string_view cmd) {
      Writer out;
      out.string(cmd);
      session.receive(
          frame(data.packet("play", "serverbound", "chat_command"), out.data));
    };

    sendChatCmd("weather rain");
    sendChatCmd("weather thunder");
    sendChatCmd("weather clear");
    require(broadcastedKeys.size() == 3 &&
                broadcastedKeys[0] == "commands.weather.set.rain" &&
                broadcastedKeys[1] == "commands.weather.set.thunder" &&
                broadcastedKeys[2] == "commands.weather.set.clear",
            "F2-R5: /weather without duration broadcasts to ops even when returning -1");

    // Verify unknown command still emits no broadcast.
    sendChatCmd("nonexistent_cmd_xyz");
    require(broadcastedKeys.size() == 3,
            "F2-R5: unknown command does not broadcast");
  }
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path assetsDir =
      (argc >= 2) ? std::filesystem::path(argv[1])
                  : std::filesystem::path("assets/protocol775");
  {
    std::error_code ec;
    if (!std::filesystem::exists(assetsDir / "packet_ids.tsv", ec)) {
      std::filesystem::path cur = std::filesystem::current_path(ec);
      for (int i = 0; i < 6 && !cur.empty(); ++i) {
        const auto cand = cur / "assets/protocol775";
        if (std::filesystem::exists(cand / "packet_ids.tsv", ec)) {
          assetsDir = cand;
          break;
        }
        const auto parent = cur.parent_path();
        if (parent == cur)
          break;
        cur = parent;
      }
    }
  }
  const std::filesystem::path scratchDir =
      (argc >= 3)
          ? std::filesystem::path(argv[2])
          : (std::filesystem::temp_directory_path() / "tuff-batch6-session-sync");
  std::filesystem::remove_all(scratchDir);
  std::filesystem::create_directories(scratchDir);

  ProtocolData data(assetsDir);
  testMaceSmashAndInteractionRange(data);
  testTrackingMarkerLeashAttributesAndCircularView(data);
  testLoginConfigAndCustomClock(data, assetsDir, scratchDir);
  testMonotonicInventoryStateId(data);
  testDamageBroadcast(data);
  testPushedMinecart(data, Blocks::AIR.defaultState());
  testPushedMinecart(data, Blocks::SOUL_SAND.defaultState());
  testPushedMinecart(data, Blocks::BEEHIVE.defaultState());
  testSyncHelpersSpectatePlacementAndAntiflight(data);
  testBatch3SessionSyncFixes(data);

  std::filesystem::remove_all(scratchDir);
  std::cout << "ALL batch6_session_sync checks PASSED.\n";
  return 0;
}
