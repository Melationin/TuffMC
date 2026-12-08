#include "tuff/network/session.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const char *msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    assert(body && bytes.empty());
    Reader r(*body);
    const int id = r.varInt();
    Bytes payload(body->begin() + static_cast<std::ptrdiff_t>(r.pos),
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
  session.receive(frame(0, out.data));

  out = {};
  out.string(name);
  out.raw(Uuid{});
  session.receive(frame(0, out.data));
  (void)drainPackets(session);

  session.receive(frame(3, {}));
  (void)drainPackets(session);

  out = {};
  out.varInt(0);
  session.receive(frame(7, out.data));
  (void)drainPackets(session);

  session.receive(frame(3, {}));
  require(session.phase() == Phase::Play, "session reached Play phase");
  (void)drainPackets(session);

  out = {};
  out.varInt(1);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            out.data));
  (void)drainPackets(session);
}

void buildFloor(World &world, int minCx = -1, int maxCx = 2, int minCz = -1,
                int maxCz = 2, int floorY = 63) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock({cx * 16 + lx, floorY, cz * 16 + lz},
                         Blocks::STONE.defaultState(), 2);
        }
      }
    }
  }
}

std::vector<std::pair<int, int>> allChunks(int minCx = -1, int maxCx = 2,
                                           int minCz = -1, int maxCz = 2) {
  std::vector<std::pair<int, int>> chunks;
  for (int cx = minCx; cx <= maxCx; ++cx)
    for (int cz = minCz; cz <= maxCz; ++cz)
      chunks.emplace_back(cx, cz);
  return chunks;
}

void placeBedNorth(World &world, Pos headPos) {
  const Pos footPos{headPos.x, headPos.y, headPos.z + 1};
  world.setBlock(footPos,
                 Blocks::RED_BED.defaultState()
                     .with("facing", "north")
                     .with("part", "foot"),
                 3);
  world.setBlock(headPos,
                 Blocks::RED_BED.defaultState()
                     .with("facing", "north")
                     .with("part", "head"),
                 3);
}

void sendUseItemOn(Session &session, const ProtocolData &data, Pos pos,
                   Direction face = Direction::Up, int hand = 0, int seq = 1) {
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
      frame(data.packet("play", "serverbound", "use_item_on"), w.data));
}

void sendMovePos(Session &session, const ProtocolData &data, Vec3 pos,
                 bool onGround = true) {
  Writer w;
  w.f64(pos.x);
  w.f64(pos.y);
  w.f64(pos.z);
  w.u8(onGround ? 1 : 0);
  session.receive(
      frame(data.packet("play", "serverbound", "move_player_pos"), w.data));
}

void sendMovePosRot(Session &session, const ProtocolData &data, Vec3 pos,
                    float yaw, float pitch, bool onGround = true) {
  Writer w;
  w.f64(pos.x);
  w.f64(pos.y);
  w.f64(pos.z);
  w.f32(yaw);
  w.f32(pitch);
  w.u8(onGround ? 1 : 0);
  session.receive(
      frame(data.packet("play", "serverbound", "move_player_pos_rot"), w.data));
}

std::optional<int> findLastTeleportId(const std::vector<CapturedPacket> &pkts,
                                      int playerPosId, Vec3 &outPos) {
  std::optional<int> result;
  for (const auto &p : pkts) {
    if (p.id != playerPosId)
      continue;
    Reader r(p.payload);
    const int tpId = r.varInt();
    outPos = {r.f64(), r.f64(), r.f64()};
    (void)r.f64();
    (void)r.f64();
    (void)r.f64();
    (void)r.f32();
    (void)r.f32();
    (void)r.i32();
    require(r.empty(), "valid ClientboundPlayerPositionPacket payload");
    result = tpId;
  }
  return result;
}

void ackTeleport(Session &session, const ProtocolData &data, int tpId) {
  Writer ack;
  ack.varInt(tpId);
  session.receive(
      frame(data.packet("play", "serverbound", "accept_teleportation"),
            ack.data));
}

struct ScopedTempDir {
  std::filesystem::path path;
  explicit ScopedTempDir(const std::string &prefix) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    path = std::filesystem::temp_directory_path() /
           (prefix + "-" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  ~ScopedTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

ServerWorldSet openWorldSetInMemory(const std::filesystem::path &dir) {
  ServerWorldOptions opts;
  opts.withChunkManagers = false;
  return ServerWorldSet::open(dir, opts);
}

// ---------------------------------------------------------------------------
// 1. 100-tick sleep -> WorldClock next morning, rain cleared, players woken,
//    and time sync broadcast to connected sessions.
// ---------------------------------------------------------------------------
void testSleepAndNightSkipWorldClocksAndWeather(const ProtocolData &data) {
  ScopedTempDir dir("tuff-sleep-night-skip");
  require(ensureWorldDirectory(dir.path, 26101), "ensureWorldDirectory");
  ServerWorldSet worlds = openWorldSetInMemory(dir.path);
  DimensionLevel *ow = worlds.overworld();
  require(ow && ow->world, "overworld exists");
  buildFloor(*ow->world);
  const Pos bedHead{4, 64, 4};
  const Pos bedFoot{4, 64, 5};
  placeBedNorth(*ow->world, bedHead);

  // Set night time (13000) and active rain + thunder.
  auto st = worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
  st.totalTicks = 13000;
  worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, st);
  worlds.syncSkyDarken();
  ow->world->setWeatherParameters(0, 6000, true, true);
  ow->world->prepareWeather();
  require(ow->world->isRaining() && ow->world->isThundering(),
          "weather starts raining and thundering");

  std::vector<Session *> sessions;
  worlds.setWorldClockChangedHandler([&](BuiltinWorldClock clock) {
    for (Session *s : sessions)
      if (!s->closed())
        s->sendWorldClockUpdate(clock);
  });
  ow->world->observers().entityAnimateObserver = [&](int eid, std::uint8_t act) {
    for (Session *s : sessions)
      if (!s->closed())
        s->sendAnimate(eid, act);
  };
  ow->world->observers().blockUpdateObserver = [&](Pos p, const BlockState &s,
                                                   int) {
    for (Session *sess : sessions)
      if (!sess->closed())
        sess->blockUpdate(p, s);
  };
  ow->world->observers().blockUpdatesBroadcastObserver = [&]() {
    for (Session *sess : sessions)
      if (!sess->closed())
        sess->flushBlockUpdates();
  };

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 6.5};
  opts.chunks = allChunks();
  opts.playerId = 5101;
  opts.spawnPlayerEntity = true;
  Session session(*ow->world, data, opts);
  sessions.push_back(&session);
  session.setWorldClockSource(worlds.metadata().worldClocks,
                              worlds.metadata().gameRules.advanceTime);
  joinPlayer(session, data, "Sleeper");
  session.setGameMode(0);
  auto sp = session.playerEntity();
  require(sp != nullptr, "player attached");
  (void)drainPackets(session);

  // Enter bed via use_item_on.
  sendUseItemOn(session, data, bedFoot, Direction::Up, 0, 1);
  require(sp->isSleeping(), "player entered bed");
  require(propertyValue(ow->world->getBlock(bedHead), PropertyKind::Occupied,
                        0) == 1,
          "bed head marked occupied");
  (void)drainPackets(session);

  // 99 ticks: still sleeping, clock has not skipped to next morning yet.
  for (int t = 0; t < ServerPlayer::kSleepDurationTicks - 1; ++t) {
    worlds.tick(true, true);
    session.tick();
  }
  require(sp->isSleeping(), "still sleeping at tick 99");
  require(sp->sleepCounter == 99, "sleepCounter == 99");
  require(worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
                  .totalTicks < 24000,
          "time has not jumped before tick 100");
  require(ow->world->weather().raining, "still raining before tick 100");
  (void)drainPackets(session);

  // 100th tick: night skip triggers!
  worlds.tick(true, true);
  session.tick();

  const auto clockAfter =
      worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
  require(clockAfter.totalTicks == 24000,
          "overworld WorldClock jumped to next morning (24000)");
  require(clockAfter.totalTicks % 24000 == 0,
          "overworld WorldClock % 24000 == 0");
  require(ow->world->dayTime() == 24000, "overworld dayTime synced to 24000");
  require(ow->world->skyDarken < 11,
          "overworld skyDarken brightened for morning");
  require(!ow->world->weather().raining && !ow->world->weather().thundering &&
              ow->world->weather().rainTime == 0 &&
              ow->world->weather().thunderTime == 0,
          "weather cycle reset on night skip");
  require(!worlds.metadata().raining && !worlds.metadata().thundering,
          "metadata weather synced as cleared");
  require(!sp->isSleeping(), "player woken after 100-tick sleep");
  require(sp->sleepCounter == 0, "sleepCounter reset after waking");
  require(propertyValue(ow->world->getBlock(bedHead), PropertyKind::Occupied,
                        0) == 0,
          "bed head occupied cleared on wake");

  const int setTimeId = data.packet("play", "clientbound", "set_time");
  const int playerPosId = data.packet("play", "clientbound", "player_position");
  const int animateId = data.packet("play", "clientbound", "animate");
  bool sawMorningTimeSync = false;
  bool sawWakeTeleport = false;
  bool sawWakeAnimate = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == setTimeId) {
      Reader r(p.payload);
      (void)r.i64();
      const int cnt = r.varInt();
      for (int i = 0; i < cnt; ++i) {
        const int cid = r.varInt();
        const std::int64_t ticks = r.varLong();
        (void)r.f32();
        (void)r.f32();
        if (cid == data.worldClockIds[0] && ticks == 24000)
          sawMorningTimeSync = true;
      }
    } else if (p.id == playerPosId) {
      sawWakeTeleport = true;
    } else if (p.id == animateId) {
      Reader r(p.payload);
      if (r.varInt() == sp->id && r.u8() == 2)
        sawWakeAnimate = true;
    }
  }
  require(sawMorningTimeSync,
          "ClientboundSetTimePacket broadcast next morning (24000)");
  require(sawWakeTeleport,
          "ClientboundPlayerPositionPacket sent to wake client");
  require(sawWakeAnimate, "ClientboundAnimatePacket(WAKE_UP=2) sent on wake");
}

// ---------------------------------------------------------------------------
// 2. Multiplayer sleep coordination & players_sleeping_percentage & spectator
// ---------------------------------------------------------------------------
void testMultiplayerSleepAndPercentageRules() {
  ScopedTempDir dir("tuff-multiplayer-sleep");
  require(ensureWorldDirectory(dir.path, 26102), "ensureWorldDirectory");
  ServerWorldSet worlds = openWorldSetInMemory(dir.path);
  DimensionLevel *ow = worlds.overworld();
  require(ow && ow->world, "overworld exists");
  buildFloor(*ow->world);
  const Pos bed1{4, 64, 4};
  const Pos bed2{7, 64, 4};
  placeBedNorth(*ow->world, bed1);
  placeBedNorth(*ow->world, bed2);

  // Start on day 2 night (24000 + 14000 = 38000).
  auto st = worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
  st.totalTicks = 38000;
  worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, st);
  worlds.syncSkyDarken();

  auto p1 = std::make_shared<ServerPlayer>(*ow->world, Vec3{4.5, 64.0, 6.5},
                                           "Player1");
  p1->creative = false;
  auto p2 = std::make_shared<ServerPlayer>(*ow->world, Vec3{7.5, 64.0, 6.5},
                                           "Player2");
  p2->creative = false;
  auto p3 = std::make_shared<ServerPlayer>(*ow->world, Vec3{10.5, 64.0, 6.5},
                                           "Spec");
  p3->setSpectator(true);
  ow->world->addEntity(p1);
  ow->world->addEntity(p2);
  ow->world->addEntity(p3);

  // Only P1 sleeps while P2 is awake (default 100%): must NOT skip!
  require(p1->sleepInBedAt(*ow->world, bed1), "P1 sleeps");
  for (int t = 0; t < 105; ++t)
    worlds.tick(true, true);
  require(p1->isSleeping() && p1->sleepCounter == 100,
          "P1 stays sleeping at 100 ticks while P2 is awake");
  require(worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
                  .totalTicks == 38105,
          "clock did not skip when only 1 of 2 players slept");

  // P2 joins bed; 99 ticks -> still waiting, 100th tick -> skips to 48000 and wakes both!
  require(p2->sleepInBedAt(*ow->world, bed2), "P2 sleeps");
  for (int t = 0; t < 99; ++t)
    worlds.tick(true, true);
  require(p1->isSleeping() && p2->isSleeping(),
          "both stay sleeping until P2 reaches 100");
  worlds.tick(true, true);

  const std::int64_t morning2 =
      worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
          .totalTicks;
  require(morning2 == 48000 && morning2 % 24000 == 0,
          "multiplayer sleep jumps to day 2 morning (48000)");
  require(!p1->isSleeping() && !p2->isSleeping(),
          "both sleeping players woken together");
  require(propertyValue(ow->world->getBlock(bed1), PropertyKind::Occupied, 0) ==
              0 &&
          propertyValue(ow->world->getBlock(bed2), PropertyKind::Occupied, 0) ==
              0,
          "both beds unoccupied after wake");

  // players_sleeping_percentage = 50: 1 of 2 non-spectators triggers skip (ignores spectator P3).
  ow->world->rules.playersSleepingPercentage = 50;
  st = worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
  st.totalTicks = 48000 + 14000; // 62000
  worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, st);
  worlds.syncSkyDarken();

  require(p1->sleepInBedAt(*ow->world, bed1), "P1 sleeps at 50% rule");
  for (int t = 0; t < 100; ++t)
    worlds.tick(true, true);
  require(worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
                  .totalTicks == 72000,
          "50% sleeping percentage skipped night with 1 of 2 non-spectators");
  require(!p1->isSleeping(), "P1 woken under 50% rule");
}

// ---------------------------------------------------------------------------
// 3. Gamerule gating (advance_time=false, advance_weather=false) & non-sky dim
// ---------------------------------------------------------------------------
void testSleepRuleGatingAndNonSkyDimension() {
  // 3a. advance_time = false skips time jump while waking players and clearing rain.
  {
    ScopedTempDir dir("tuff-sleep-no-adv-time");
    require(ensureWorldDirectory(dir.path, 26103), "ensureWorldDirectory");
    ServerWorldSet worlds = openWorldSetInMemory(dir.path);
    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->world, "overworld exists");
    buildFloor(*ow->world);
    const Pos bed{4, 64, 4};
    placeBedNorth(*ow->world, bed);

    auto st = worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
    st.totalTicks = 15000;
    worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, st);
    worlds.syncSkyDarken();
    worlds.metadata().gameRules.advanceTime = false;
    ow->world->rules.advanceTime = false;
    ow->world->setWeatherParameters(0, 6000, true, false);
    ow->world->prepareWeather();

    auto sp = std::make_shared<ServerPlayer>(*ow->world, Vec3{4.5, 64.0, 6.5},
                                             "NoAdvTime");
    sp->creative = false;
    ow->world->addEntity(sp);
    require(sp->sleepInBedAt(*ow->world, bed), "sleep with advance_time=false");
    for (int t = 0; t < 100; ++t)
      worlds.tick(true, true);

    require(!sp->isSleeping(), "player still wakes when advance_time=false");
    require(worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
                    .totalTicks == 15000,
            "disabled advance_time skips time jump");
    require(ow->world->dayTime() == 15000, "dayTime unchanged when disabled");
    require(!ow->world->weather().raining,
            "advance_weather=true still resets weather");
  }

  // 3b. advance_weather = false preserves rain on night skip.
  {
    ScopedTempDir dir("tuff-sleep-no-adv-weather");
    require(ensureWorldDirectory(dir.path, 26104), "ensureWorldDirectory");
    ServerWorldSet worlds = openWorldSetInMemory(dir.path);
    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->world, "overworld exists");
    buildFloor(*ow->world);
    const Pos bed{4, 64, 4};
    placeBedNorth(*ow->world, bed);

    auto st = worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
    st.totalTicks = 15000;
    worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, st);
    worlds.syncSkyDarken();
    ow->world->rules.advanceWeather = false;
    ow->world->setWeatherParameters(0, 6000, true, false);
    ow->world->prepareWeather();

    auto sp = std::make_shared<ServerPlayer>(*ow->world, Vec3{4.5, 64.0, 6.5},
                                             "NoAdvWeather");
    sp->creative = false;
    ow->world->addEntity(sp);
    require(sp->sleepInBedAt(*ow->world, bed),
            "sleep with advance_weather=false");
    for (int t = 0; t < 100; ++t)
      worlds.tick(true, true);

    require(!sp->isSleeping(), "player wakes with advance_weather=false");
    require(worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
                    .totalTicks == 24000,
            "overworld clock still jumps with advance_time=true");
    require(ow->world->weather().raining,
            "disabled advance_weather keeps rain active");
  }

  // 3c. Dimension without sky light does NOT jump overworld clock.
  {
    ScopedTempDir dir("tuff-sleep-no-skylight");
    require(ensureWorldDirectory(dir.path, 26105), "ensureWorldDirectory");
    ServerWorldSet worlds = openWorldSetInMemory(dir.path);
    auto st = worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld);
    st.totalTicks = 15000;
    worlds.metadata().worldClocks.setClock(BuiltinWorldClock::Overworld, st);

    auto customDim = std::make_unique<DimensionLevel>();
    customDim->stem = {"custom:cavern", "custom:cavern", overworldDimensionType()};
    customDim->stem.type.id = "custom:cavern";
    customDim->stem.type.hasSkyLight = false;
    customDim->world = std::make_unique<World>(customDim->stem.type, 1000000,
                                               "custom:cavern");
    World *cw = customDim->world.get();
    worlds.levels().push_back(std::move(customDim));
    worlds.bindNightSkippedObservers();
    worlds.syncSkyDarken();

    buildFloor(*cw);
    const Pos bed{4, 64, 4};
    placeBedNorth(*cw, bed);
    auto sp = std::make_shared<ServerPlayer>(*cw, Vec3{4.5, 64.0, 6.5},
                                             "CavernSleeper");
    sp->creative = false;
    cw->addEntity(sp);
    require(sp->sleepInBedAt(*cw, bed), "sleep in non-skylight dimension");
    for (int t = 0; t < 100; ++t)
      worlds.tick(true, true);

    require(!sp->isSleeping(), "player wakes in non-skylight dimension");
    require(worlds.metadata().worldClocks.state(BuiltinWorldClock::Overworld)
                    .totalTicks == 15100,
            "non-skylight dimension sleep does not jump Overworld clock");
  }
}

// ---------------------------------------------------------------------------
// 4. Authoritative player movement validation & player_position rollback
// ---------------------------------------------------------------------------
void testAuthoritativeMovementValidation(const ProtocolData &data) {
  const int playerPosId = data.packet("play", "clientbound", "player_position");

  World world;
  buildFloor(world, -2, 3, -2, 2, 63);
  // 2-high solid wall at x=8, z=4..5; 1-high slab at (6, 64, 4); pressure plate at (7, 64, 4)?
  // Actually keep x=6..7 clear for walking, place wall at x=10 and slab at (6, 64, 5).
  world.setBlock({6, 64, 6},
                 Blocks::STONE_SLAB.defaultState().with("type", "bottom"), 3);
  world.setBlock({7, 64, 4}, Blocks::OAK_PRESSURE_PLATE.defaultState(), 3);
  // Solid 1-block-thick, 2-block-tall wall at x=10, z=4.
  world.setBlock({10, 64, 4}, Blocks::STONE.defaultState(), 3);
  world.setBlock({10, 65, 4}, Blocks::STONE.defaultState(), 3);
  // Solid 1-block ceiling above (9, 66, 4).
  world.setBlock({9, 66, 4}, Blocks::STONE.defaultState(), 3);

  ServerOptions opts;
  opts.spawn = {4.5, 64.0, 4.5};
  opts.chunks = allChunks(-2, 3, -2, 2);
  opts.playerId = 5201;
  opts.spawnPlayerEntity = true;
  Session session(world, data, opts);
  joinPlayer(session, data, "Mover");
  session.setGameMode(0); // Survival
  auto sp = session.playerEntity();
  require(sp != nullptr, "player attached");
  (void)drainPackets(session);

  // 4a. Valid survival walk, jump, pressure plate, and slab step-up accepted.
  sendMovePos(session, data, {5.5, 64.0, 4.5}, true);
  require(std::abs(sp->position.x - 5.5) < 1e-6, "valid walk accepted");
  require(drainPackets(session).empty(), "no rollback packet on valid walk");

  sendMovePos(session, data, {5.5, 64.42, 4.5}, false);
  require(std::abs(sp->position.y - 64.42) < 1e-6, "valid jump accepted");
  sendMovePos(session, data, {5.5, 64.0, 4.5}, true);
  require(std::abs(sp->position.y - 64.0) < 1e-6, "valid land accepted");

  sendMovePos(session, data, {7.5, 64.0, 4.5}, true);
  require(std::abs(sp->position.x - 7.5) < 1e-6,
          "walking onto non-colliding pressure plate accepted");
  require(world.getBlock({7, 64, 4}).getView("powered") == "true",
          "pressure plate powered");

  // Step up onto bottom slab at (6, 64, 6) from (5.5, 64.0, 6.5).
  sendMovePos(session, data, {5.5, 64.0, 6.5}, true);
  sendMovePos(session, data, {6.3, 64.5, 6.5}, true);
  require(std::abs(sp->position.x - 6.3) < 1e-6 &&
              std::abs(sp->position.y - 64.5) < 1e-6,
          "valid step-up onto bottom slab accepted");
  sendMovePos(session, data, {5.5, 64.0, 6.5}, true);
  sendMovePos(session, data, {5.5, 64.0, 4.5}, true);
  sendMovePos(session, data, {9.5, 64.0, 4.5}, true);
  require(std::abs(sp->position.x - 9.5) < 1e-6 &&
              std::abs(sp->position.z - 4.5) < 1e-6,
          "positioned directly in front of x=10 wall");
  (void)drainPackets(session);

  // 4b. Moving INTO solid wall at x=10 rejected with player_position rollback.
  sendMovePos(session, data, {10.2, 64.0, 4.5}, true);
  require(std::abs(sp->position.x - 9.5) < 1e-6 &&
              std::abs(session.playerPosition().x - 9.5) < 1e-6,
          "moving into solid wall kept authoritative position");
  {
    Vec3 tpPos{};
    auto tpId = findLastTeleportId(drainPackets(session), playerPosId, tpPos);
    require(tpId.has_value() && (tpPos - Vec3{9.5, 64.0, 4.5}).lengthSqr() < 1e-9,
            "player_position rollback sent when moving into solid wall");
    ackTeleport(session, data, *tpId);
  }

  // 4c. No-clipping straight THROUGH 1-block solid wall (9.5 -> 11.5, distSq=4 < 100) rejected!
  sendMovePos(session, data, {11.5, 64.0, 4.5}, true);
  require(std::abs(sp->position.x - 9.5) < 1e-6 &&
              std::abs(session.playerPosition().x - 9.5) < 1e-6,
          "no-clip through 1-block solid wall rejected");
  {
    Vec3 tpPos{};
    auto tpId = findLastTeleportId(drainPackets(session), playerPosId, tpPos);
    require(tpId.has_value() && (tpPos - Vec3{9.5, 64.0, 4.5}).lengthSqr() < 1e-9,
            "player_position rollback sent on wall no-clip");
    ackTeleport(session, data, *tpId);
  }

  // 4d. Moving head UP into solid ceiling at (9, 66, 4) rejected via new-overlap check!
  sendMovePos(session, data, {9.5, 65.5, 4.5}, false);
  require(std::abs(sp->position.y - 64.0) < 1e-6,
          "vertical collision into solid ceiling rejected");
  {
    Vec3 tpPos{};
    auto tpId = findLastTeleportId(drainPackets(session), playerPosId, tpPos);
    require(tpId.has_value() && (tpPos - Vec3{9.5, 64.0, 4.5}).lengthSqr() < 1e-9,
            "player_position rollback sent on ceiling phase");
    ackTeleport(session, data, *tpId);
  }

  // 4e. Survival speed-hack (9.5 -> -3.5, dx=-13, distSq=169 > 100.0) rejected!
  sendMovePosRot(session, data, {-3.5, 64.0, 4.5}, 45.0f, 10.0f, true);
  require(std::abs(sp->position.x - 9.5) < 1e-6,
          "survival speed-hack rejected");
  {
    Vec3 tpPos{};
    auto tpId = findLastTeleportId(drainPackets(session), playerPosId, tpPos);
    require(tpId.has_value() && (tpPos - Vec3{9.5, 64.0, 4.5}).lengthSqr() < 1e-9,
            "player_position rollback sent on survival speed-hack");
    ackTeleport(session, data, *tpId);
  }

  // 4f. Elytra fall-flying allows >100.0 up to 300.0, rejects >300.0.
  sp->setSharedFlag(Entity::kFlagFallFlying, true);
  sendMovePos(session, data, {-4.5, 64.0, 4.5}, false); // dx = -14 -> 196 <= 300
  require(std::abs(sp->position.x - (-4.5)) < 1e-6,
          "elytra move with distSq=196 <= 300 accepted");
  require(drainPackets(session).empty(), "no rollback for valid elytra move");

  sendMovePos(session, data, {15.5, 64.0, 4.5}, false); // dx = 20 -> 400 > 300
  require(std::abs(sp->position.x - (-4.5)) < 1e-6,
          "elytra speed-hack distSq=400 > 300 rejected");
  {
    Vec3 tpPos{};
    auto tpId = findLastTeleportId(drainPackets(session), playerPosId, tpPos);
    require(tpId.has_value() &&
                (tpPos - Vec3{-4.5, 64.0, 4.5}).lengthSqr() < 1e-9,
            "player_position rollback sent on elytra speed-hack");
    ackTeleport(session, data, *tpId);
  }
  sp->setSharedFlag(Entity::kFlagFallFlying, false);

  // 4g. Creative mode skips block collision and uses Vanilla's 100.0 threshold (S5A-P1-7).
  session.setGameMode(1);
  (void)drainPackets(session);
  sendMovePos(session, data, {4.5, 64.0, 4.5}, true); // dx=9 (81 <= 100) into/past wall
  require(std::abs(sp->position.x - 4.5) < 1e-6,
          "creative move distSq=81 <= 100 accepted");
  sendMovePos(session, data, {19.5, 64.0, 4.5}, true); // dx=15 (225 > 100)
  require(std::abs(sp->position.x - 4.5) < 1e-6,
          "creative speed > 100 rejected per Vanilla 26.1");
  {
    Vec3 tpPos{};
    auto tpId = findLastTeleportId(drainPackets(session), playerPosId, tpPos);
    require(tpId.has_value(), "creative speed-hack triggers rollback");
    ackTeleport(session, data, *tpId);
  }

  // 4h. NaN disconnects session; finite out-of-range coordinates clamp (S5A-P1-7).
  {
    ServerOptions optsBad = opts;
    optsBad.playerId = 5202;
    Session nanSession(world, data, optsBad);
    joinPlayer(nanSession, data, "NanMover");
    sendMovePos(nanSession, data,
                {std::numeric_limits<double>::quiet_NaN(), 64.0, 4.5}, true);
    require(nanSession.closed(), "NaN movement disconnects session");

    optsBad.playerId = 5203;
    Session oobSession(world, data, optsBad);
    joinPlayer(oobSession, data, "OobMover");
    sendMovePos(oobSession, data, {30000001.0, 64.0, 4.5}, true);
    require(!oobSession.closed(),
            "finite out-of-world movement clamps instead of disconnecting");
  }
}

// ---------------------------------------------------------------------------
// 5. Explosion player knockback velocity + ClientboundExplodePacket payload
// ---------------------------------------------------------------------------
void testExplosionPlayerKnockbackAndSpeedAllowance(const ProtocolData &data) {
  const int explodeId = data.packet("play", "clientbound", "explode");

  World world;
  buildFloor(world, -1, 5, -1, 2, 63);
  std::vector<Session *> sessions;
  world.observers().explosionObserver = [&](Vec3 center, float radius,
                                            int blockCount) {
    const auto &hitPlayers = world.lastExplosionResult().hitPlayers;
    for (Session *s : sessions) {
      if (s->closed())
        continue;
      std::optional<Vec3> kb;
      if (auto sp = s->playerEntity()) {
        for (const auto &hp : hitPlayers) {
          if (hp.entityId == sp->id) {
            kb = hp.knockback;
            break;
          }
        }
      }
      s->explosion(center, radius, blockCount, kb);
    }
  };

  ServerOptions optsSurv;
  optsSurv.spawn = {6.5, 64.0, 4.5};
  optsSurv.chunks = allChunks(-1, 5, -1, 2);
  optsSurv.playerId = 5301;
  optsSurv.spawnPlayerEntity = true;
  Session surv(world, data, optsSurv);
  sessions.push_back(&surv);
  joinPlayer(surv, data, "ExplSurv");
  surv.setGameMode(0);

  ServerOptions optsSpec = optsSurv;
  optsSpec.playerId = 5302;
  Session spec(world, data, optsSpec);
  sessions.push_back(&spec);
  joinPlayer(spec, data, "ExplSpec");
  spec.setGameMode(3);

  ServerOptions optsFly = optsSurv;
  optsFly.playerId = 5303;
  Session fly(world, data, optsFly);
  sessions.push_back(&fly);
  joinPlayer(fly, data, "ExplFly");
  fly.setGameMode(1);
  fly.playerEntity()->flying = true;

  ServerOptions optsFar = optsSurv;
  optsFar.spawn = {70.5, 64.0, 4.5};
  optsFar.playerId = 5304;
  Session far(world, data, optsFar);
  sessions.push_back(&far);
  joinPlayer(far, data, "ExplFar");
  far.setGameMode(0);

  (void)drainPackets(surv);
  (void)drainPackets(spec);
  (void)drainPackets(fly);
  (void)drainPackets(far);

  const Vec3 center{4.5, 64.5, 4.5};
  const ExplosionResult res = world.explode(
      nullptr, center, 4.0f, false, nullptr, ExplosionInteraction::Tnt);
  require(res.hitPlayers.size() == 1 &&
              res.hitPlayers[0].entityId == surv.playerEntity()->id,
          "only non-flying/non-spectator survival player in hitPlayers");

  const Vec3 expectedKb = res.hitPlayers[0].knockback;
  require(expectedKb.x > 0.2 && expectedKb.lengthSqr() > 0.05,
          "computed knockback vector pushes away from explosion center");
  require((surv.playerEntity()->deltaMovement - expectedKb).lengthSqr() < 1e-12,
          "explosion applied knockback velocity to ServerPlayer::deltaMovement");

  auto extractKnockback = [&](Session &s, bool &sawExplode) -> std::optional<Vec3> {
    sawExplode = false;
    for (const auto &p : drainPackets(s)) {
      if (p.id != explodeId)
        continue;
      sawExplode = true;
      Reader r(p.payload);
      (void)r.f64();
      (void)r.f64();
      (void)r.f64();
      (void)r.f32();
      (void)r.i32();
      if (!r.bool_())
        return std::nullopt;
      return Vec3{r.f64(), r.f64(), r.f64()};
    }
    return std::nullopt;
  };

  bool sawSurv = false, sawSpec = false, sawFly = false, sawFar = false;
  const auto kbSurv = extractKnockback(surv, sawSurv);
  const auto kbSpec = extractKnockback(spec, sawSpec);
  const auto kbFly = extractKnockback(fly, sawFly);
  const auto kbFar = extractKnockback(far, sawFar);
  require(sawSurv && kbSurv.has_value() &&
              (*kbSurv - expectedKb).lengthSqr() < 1e-12,
          "ClientboundExplodePacket carries exact knockback for affected player");
  require(sawSpec && !kbSpec.has_value(),
          "spectator receives empty optional knockback");
  require(sawFly && !kbFly.has_value(),
          "creative-flying player receives empty optional knockback");
  require(!sawFar, "out-of-range player (>64 blocks) receives no explode packet");

  // Expected velocity from server explosion allows corresponding client motion.
  surv.playerEntity()->setDeltaMovement({11.0, 0.0, 0.0});
  sendMovePos(surv, data, {17.5, 64.0, 4.5}, false);
  require(std::abs(surv.playerEntity()->position.x - 17.5) < 1e-6,
          "move covered by expected explosion deltaMovement accepted");
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  const ProtocolData data(argv[1]);

  testSleepAndNightSkipWorldClocksAndWeather(data);
  testMultiplayerSleepAndPercentageRules();
  testSleepRuleGatingAndNonSkyDimension();
  testAuthoritativeMovementValidation(data);
  testExplosionPlayerKnockbackAndSpeedAllowance(data);

  std::cout << "player_physics_and_sleep_tests passed\n";
  return 0;
}
