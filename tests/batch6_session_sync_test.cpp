#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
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
    session.receive(frame(
        data.packet("configuration", "serverbound", "keep_alive"), w.data));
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

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path assetsDir =
      (argc >= 2) ? std::filesystem::path(argv[1])
                  : std::filesystem::path("/home/zhddsj/cpp/redstone-cpp/assets/protocol775");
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
  testSyncHelpersSpectatePlacementAndAntiflight(data);

  std::filesystem::remove_all(scratchDir);
  std::cout << "ALL batch6_session_sync checks PASSED.\n";
  return 0;
}
