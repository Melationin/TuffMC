#include "redstone/commands/command.hpp"
#include "redstone/world/level/world.hpp"
#include "redstone/world/block/random_tick.hpp"
#include "redstone/world/level/server_worlds.hpp"
#include "redstone/world/chunk/storage.hpp"
#ifdef REDSTONE_HAVE_PROTOCOL
#include "redstone/network/session.hpp"
#include "redstone/world/level/world_observers.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace redstone;

namespace {

void require(bool cond, const char *msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

void setChunkUniformBiome(World &world, int chunkX, int chunkZ,
                          std::string_view biomeId) {
  for (int sy = world.minY() >> 4; sy < (world.maxY() >> 4); ++sy) {
    auto biomes = std::make_shared<SectionBiomes>();
    biomes->palette.emplace_back(biomeId);
    biomes->indices.fill(0);
    world.setSectionBiomes(chunkX, sy, chunkZ, std::move(biomes));
  }
}

void testFreshWorldStaysClear() {
  World world(-64, 320);
  require(!world.weather().raining && !world.weather().thundering, "fresh world is not raining/thundering");
  require(world.weather().rainLevel == 0.0f && world.weather().thunderLevel == 0.0f,
          "fresh world levels start at 0");
  require(!world.isRaining() && !world.isThundering(),
          "fresh world isRaining/isThundering false");

  for (int i = 0; i < 100; ++i) {
    world.tick();
    require(!world.weather().raining && !world.isRaining(),
            "fresh world does not spontaneously start raining on early ticks");
    require(world.weather().rainTime >= 11900,
            "fresh world rolls RAIN_DELAY >= 12000 on tick 1");
    require(world.weather().thunderTime >= 11900,
            "fresh world rolls THUNDER_DELAY >= 12000 on tick 1");
  }
}

void testWeatherTransitionsSkyDarkenAndDimensions() {
  World world(-64, 320);
  std::vector<std::tuple<std::uint8_t, float, bool>> emitted;
  world.observers().weatherEventObserver = [&](std::uint8_t event, float param,
                                   bool dimOnly) {
    emitted.emplace_back(event, param, dimOnly);
  };

  // Clear -> Rain: ramps +0.01f per tick; isRaining() flips once rainLevel > 0.2.
  world.setWeatherParameters(0, 6000, true, false);
  for (int i = 1; i <= 25; ++i) {
    world.tick();
    const float expected = std::min(1.0f, 0.01f * static_cast<float>(i));
    require(std::abs(world.weather().rainLevel - expected) < 1e-5f,
            "rainLevel ramps by 0.01f/tick");
    require(world.weather().thunderLevel == 0.0f, "thunderLevel stays 0 during rain");
  }
  require(world.isRaining(), "isRaining() becomes true when rainLevel > 0.2");
  require(!world.isThundering(), "not thundering during rain");

  // Ramp to full rain (1.0f) and verify 26.1 skyDarken attenuation:
  // skyLight = 15 + 0.3125 * (4 - 15) = 11.5625 => skyDarken = (int)(15 - 11.5625) = 3.
  for (int i = 26; i <= 100; ++i)
    world.tick();
  require(std::abs(world.weather().rainLevel - 1.0f) < 1e-5f, "rainLevel reaches 1.0");
  require(world.skyDarken == 3, "full rain at noon gives skyDarken == 3");

  // Check emitted events include START_RAINING (1) and RAIN_LEVEL_CHANGE (7).
  const bool hasStartRain = std::any_of(emitted.begin(), emitted.end(),
                                        [](const auto &e) {
                                          return std::get<0>(e) == 1;
                                        });
  const bool hasRainLevel = std::any_of(emitted.begin(), emitted.end(),
                                        [](const auto &e) {
                                          return std::get<0>(e) == 7;
                                        });
  require(hasStartRain && hasRainLevel,
          "weather transitions emit START_RAINING(1) and RAIN_LEVEL_CHANGE(7)");

  // Rain -> Thunder: thunderLevel ramps +0.01f/tick up to 1.0 => skyDarken = 5.
  world.setWeatherParameters(0, 6000, true, true);
  for (int i = 1; i <= 100; ++i)
    world.tick();
  require(std::abs(world.weather().thunderLevel - 1.0f) < 1e-5f,
          "thunderLevel reaches 1.0");
  require(world.isThundering(), "isThundering() true at full thunder");
  require(world.skyDarken == 5, "full thunder at noon gives skyDarken == 5");
  const bool hasThunderLevel = std::any_of(emitted.begin(), emitted.end(),
                                           [](const auto &e) {
                                             return std::get<0>(e) == 8;
                                           });
  require(hasThunderLevel, "thunder emits THUNDER_LEVEL_CHANGE(8)");

  // Thunder -> Clear: ramps down -0.01f/tick, emits STOP_RAINING (2).
  emitted.clear();
  world.setWeatherParameters(6000, 0, false, false);
  for (int i = 1; i <= 101; ++i)
    world.tick();
  require(world.weather().rainLevel == 0.0f && world.weather().thunderLevel == 0.0f,
          "clear ramps both levels back to 0");
  require(!world.isRaining() && !world.isThundering(),
          "clear ends rain and thunder");
  require(world.skyDarken == 0, "clear at noon restores skyDarken == 0");
  const bool hasStopRain = std::any_of(emitted.begin(), emitted.end(),
                                       [](const auto &e) {
                                         return std::get<0>(e) == 2;
                                       });
  require(hasStopRain, "rain end emits STOP_RAINING(2)");

  // Nether & End ignore weather cycle.
  World nether(netherDimensionType(), 100000, "minecraft:the_nether");
  nether.setWeatherParameters(0, 6000, true, true);
  for (int i = 0; i < 50; ++i)
    nether.tick();
  require(!nether.canHaveWeather() && !nether.isRaining() &&
              !nether.isThundering(),
          "Nether ignores weather");
  require(nether.weather().rainLevel == 0.0f && nether.weather().thunderLevel == 0.0f,
          "Nether keeps rain/thunder levels at 0");

  World end(endDimensionType(), 100000, "minecraft:the_end");
  end.setWeatherParameters(0, 6000, true, true);
  for (int i = 0; i < 50; ++i)
    end.tick();
  require(!end.canHaveWeather() && !end.isRaining() && !end.isThundering(),
          "End ignores weather");
  require(end.weather().rainLevel == 0.0f && end.weather().thunderLevel == 0.0f,
          "End keeps rain/thunder levels at 0");
}

void testIsRainingAtAndFarmland() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(2, 0);
  setChunkUniformBiome(world, 0, 0, "minecraft:plains");
  setChunkUniformBiome(world, 1, 0, "minecraft:desert");
  setChunkUniformBiome(world, 2, 0, "minecraft:snowy_plains");

  const Pos plainsSoil{4, 63, 4};
  const Pos plainsRoofSoil{8, 63, 4};
  const Pos desertSoil{20, 63, 4};
  const Pos snowySoil{36, 63, 4};
  const BlockState dryFarm =
      Blocks::FARMLAND.defaultState().with("moisture", "0");

  world.setBlock(plainsSoil, dryFarm, 0);
  world.setBlock(plainsRoofSoil, dryFarm, 0);
  world.setBlock({8, 70, 4}, Blocks::STONE.defaultState(), 0); // roof
  world.setBlock(desertSoil, dryFarm, 0);
  world.setBlock(snowySoil, dryFarm, 0);

  // When clear: isRainingAt is false everywhere.
  require(!world.isRainingAt(plainsSoil.relative(Direction::Up)),
          "not raining when clear");

  // Start rain immediately.
  world.setWeatherParameters(0, 6000, true, false);
  world.setRainLevel(1.0f);
  require(world.isRainingAt(plainsSoil.relative(Direction::Up)),
          "plains open sky is raining");
  require(!world.isRainingAt(plainsRoofSoil.relative(Direction::Up)),
          "under roof is not raining");
  require(!world.isRainingAt(desertSoil.relative(Direction::Up)),
          "desert biome has no rain");
  require(!world.isRainingAt(snowySoil.relative(Direction::Up)),
          "snowy_plains precipitates snow, not rain");
  require(world.precipitationAt(snowySoil.relative(Direction::Up)) ==
              Precipitation::Snow,
          "snowy_plains precipitationAt returns Snow");

  // Farmland randomTick behavior via World::tick with high randomTickSpeed.
  world.rules.randomTickSpeed = 4096;
  for (int i = 0; i < 40; ++i)
    world.tick();

  require(world.getBlock(plainsSoil).getView("moisture") == "7",
          "farmland under rain hydrates to moisture=7");
  require(world.getBlock(plainsRoofSoil).is(Blocks::DIRT),
          "farmland under roof dries to dirt without water");
  require(world.getBlock(desertSoil).is(Blocks::DIRT),
          "farmland in desert dries to dirt without water");
}

void testTickPrecipitationIceSnowAndCauldron() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  setChunkUniformBiome(world, 0, 0, "minecraft:snowy_plains");

  // 1) Ice freezing when clear (requires cold biome + non-surrounded water source + blockLight < 10).
  // Put stone anchor beside water so it is not surrounded on all 4 horizontal sides.
  world.setBlock({2, 62, 2}, Blocks::STONE.defaultState(), 0);
  world.setBlock({3, 62, 2}, Blocks::WATER.defaultState().with("level", "0"), 0);

  // With lighting enabled and a torch nearby, blockLight >= 10 prevents freezing.
  world.setBlock({3, 62, 3}, Blocks::TORCH.defaultState(), 0);
  world.enableLighting();
  world.lightService()->waitIdleForTesting();
  world.lightService()->drainPublished();
  require(world.blockBrightness({3, 62, 2}).value_or(0) >= 10,
          "torch raises adjacent water block light >= 10");
  world.tickPrecipitation({3, 0, 2});
  require(world.getBlock({3, 62, 2}).is(Blocks::WATER),
          "water with blockLight >= 10 does not freeze");

  // Remove torch -> blockLight drops < 10 -> water freezes to ICE even when clear.
  world.setBlock({3, 62, 3}, Blocks::AIR.defaultState(), 3);
  world.drainLightPublications();
  world.lightService()->waitIdleForTesting();
  world.lightService()->drainPublished();
  require(world.blockBrightness({3, 62, 2}).value_or(15) < 10,
          "water blockLight drops < 10 after torch removal");
  world.tickPrecipitation({3, 0, 2});
  require(world.getBlock({3, 62, 2}).is(Blocks::ICE),
          "exposed cold-biome water source freezes to ICE");

  // 2) Snow accumulation while raining up to min(maxSnowAccumulationHeight, 8).
  world.setBlock({6, 62, 6}, Blocks::STONE.defaultState(), 0);
  world.setWeatherParameters(0, 6000, true, false);
  world.setRainLevel(1.0f);
  world.rules.maxSnowAccumulationHeight = 3;

  for (int step = 1; step <= 5; ++step) {
    world.tickPrecipitation({6, 0, 6});
    const BlockState snow = world.getBlock({6, 63, 6});
    require(snow.is(Blocks::SNOW), "snow placed on stone during rain");
    const int expectedLayers = std::min(step, 3);
    require(snow.getView("layers") == std::to_string(expectedLayers),
            "snow layers accumulate up to maxSnowAccumulationHeight");
  }

  // 3) Cauldron precipitation fill in temperate rain biome.
  world.loadChunk(1, 0);
  setChunkUniformBiome(world, 1, 0, "minecraft:plains");
  world.setBlock({20, 62, 4}, Blocks::CAULDRON.defaultState(), 0);
  for (int i = 0; i < 400; ++i) {
    world.tickPrecipitation({20, 0, 4});
    if (world.getBlock({20, 62, 4}).is(Blocks::WATER_CAULDRON))
      break;
  }
  require(world.getBlock({20, 62, 4}).is(Blocks::WATER_CAULDRON),
          "cauldron fills with water under rain precipitation");
}

void testLevelDatWeatherPersistence(const std::filesystem::path &scratchRoot) {
  const std::filesystem::path dir = scratchRoot / "weather_persist";
  std::filesystem::remove_all(dir);
  require(ensureWorldDirectory(dir, 12345LL), "fresh world created");

  {
    WorldMetadata meta = loadWorldMetadata(dir);
    setWorldMetadataWeather(meta, 123, 456, 789, true, true);
    meta.gameRules.advanceWeather = false;
    meta.gameRules.maxSnowAccumulationHeight = 5;
    saveWorldGameRules(dir, meta.gameRules);
    saveWorldMetadata(dir, meta);
  }
  {
    const WorldMetadata loaded = loadWorldMetadata(dir);
    require(loaded.clearWeatherTime == 123, "clearWeatherTime round-trips");
    require(loaded.rainTime == 456, "rainTime round-trips");
    require(loaded.thunderTime == 789, "thunderTime round-trips");
    require(loaded.raining == true, "raining round-trips");
    require(loaded.thundering == true, "thundering round-trips");
    require(loaded.gameRules.advanceWeather == false,
            "advance_weather gamerule round-trips");
    require(loaded.gameRules.maxSnowAccumulationHeight == 5,
            "max_snow_accumulation_height gamerule round-trips");
  }

  // ServerWorldSet::open applies metadata weather & prepares rain/thunder levels,
  // ticks, and saves updated state back to level.dat.
  {
    ServerWorldOptions opts;
    opts.withChunkManagers = false;
    ServerWorldSet worlds = ServerWorldSet::open(dir, opts);
    DimensionLevel *ow = worlds.overworld();
    require(ow && ow->world, "overworld opened");
    require(ow->world->weather().raining && ow->world->weather().thundering,
            "ServerWorldSet applies raining/thundering");
    require(ow->world->weather().rainLevel == 1.0f && ow->world->weather().thunderLevel == 1.0f,
            "ServerWorldSet prepareWeather sets levels to 1.0f when loaded raining/thundering");
    require(!ow->world->rules.advanceWeather &&
                ow->world->rules.maxSnowAccumulationHeight == 5,
            "ServerWorldSet applies weather gamerules");

    ow->world->setWeatherParameters(50, 0, false, false);
    ow->world->rules.advanceWeather = true;
    worlds.tick(true, true);
    worlds.saveMetadataAndTickets();
  }
  {
    const WorldMetadata reloaded = loadWorldMetadata(dir);
    require(reloaded.clearWeatherTime == 49,
            "ServerWorldSet saves decremented clearWeatherTime");
    require(!reloaded.raining && !reloaded.thundering,
            "ServerWorldSet saves cleared weather flags");
  }
  std::filesystem::remove_all(dir);
}

void testWeatherAndGameruleCommands(const std::filesystem::path &protocolDir) {
  command::Dispatcher dispatcher;
  command::registerWeatherCommand(dispatcher);
  command::registerGameRuleCommand(dispatcher);

  World world(-64, 320);
  WorldGameRules rules;
  command::Context ctx;
  ctx.world = &world;
  ctx.gameRules = &rules;

  command::Source admin;
  admin.permissionLevel = 2;
  admin.name = "Admin";
  admin.world = &world;

  require(dispatcher.run("weather rain 10s", admin, ctx) == 200,
          "/weather rain 10s returns 200 ticks");
  require(world.weather().raining && !world.weather().thundering && world.weather().rainTime == 200 &&
              world.weather().clearWeatherTime == 0,
          "/weather rain 10s sets rain state");

  require(dispatcher.run("weather thunder 50", admin, ctx) == 50,
          "/weather thunder 50 returns 50");
  require(world.weather().raining && world.weather().thundering && world.weather().rainTime == 50 &&
              world.weather().thunderTime == 50,
          "/weather thunder 50 sets thunder state");

  require(dispatcher.run("weather clear 100", admin, ctx) == 100,
          "/weather clear 100 returns 100");
  require(!world.weather().raining && !world.weather().thundering && world.weather().clearWeatherTime == 100,
          "/weather clear 100 sets clear state");

  require(dispatcher.run("weather rain", admin, ctx) >= 12000,
          "/weather rain default samples RAIN_DURATION >= 12000");
  require(world.weather().raining, "/weather rain default enables rain");

  require(dispatcher.run("gamerule advance_weather false", admin, ctx) == 0,
          "/gamerule advance_weather false executes");
  require(!rules.advanceWeather && !world.rules.advanceWeather,
          "advance_weather disabled on rules and world");
  require(dispatcher.run("gamerule max_snow_accumulation_height 4", admin, ctx) == 4,
          "/gamerule max_snow_accumulation_height 4 executes");
  require(rules.maxSnowAccumulationHeight == 4 &&
              world.rules.maxSnowAccumulationHeight == 4,
          "max_snow_accumulation_height updated to 4");

#ifdef REDSTONE_HAVE_PROTOCOL
  if (!protocolDir.empty() && std::filesystem::exists(protocolDir)) {
    const net::ProtocolData protoData(protocolDir);
    const int gameEventId = protoData.packet("play", "clientbound", "game_event");

    World netWorld(-64, 320);
    netWorld.setWeatherParameters(0, 6000, true, true);
    netWorld.setRainLevel(0.75f);
    netWorld.setThunderLevel(1.0f);

    net::ServerOptions opts;
    opts.chunks = {{0, 0}};
    net::Session session(netWorld, protoData, opts);
    session.attachCommands(&dispatcher, &ctx);

    netWorld.observers().weatherEventObserver = [&](std::uint8_t ev, float param, bool) {
      session.sendGameEvent(ev, param);
    };

    // Perform handshake -> login -> config -> play.
    auto sendPacket = [&](int id, const net::Writer &payload) {
      session.receive(net::frame(id, payload.data));
    };
    {
      net::Writer w;
      w.varInt(775);
      w.string("localhost");
      w.i16(25565);
      w.varInt(2);
      sendPacket(0, w);
    }
    {
      net::Writer w;
      w.string("WeatherTester");
      w.raw(net::Uuid{});
      sendPacket(0, w);
    }
    (void)session.takeOutput();
    session.receive(net::frame(3, {}));
    (void)session.takeOutput();
    {
      net::Writer w;
      w.varInt(0);
      sendPacket(7, w);
    }
    (void)session.takeOutput();
    session.receive(net::frame(3, {}));
    const auto joinPackets = session.takeOutput();

    std::vector<std::pair<std::uint8_t, float>> joinEvents;
    for (const auto &framed : joinPackets) {
      net::Bytes copy = framed;
      auto body = net::popFrame(copy);
      require(body.has_value(), "valid join frame");
      net::Reader r(*body);
      if (r.varInt() == gameEventId) {
        const auto ev = r.u8();
        const float p = r.f32();
        joinEvents.emplace_back(ev, p);
      }
    }
    const auto hasEvent = [&](std::uint8_t ev) {
      return std::any_of(joinEvents.begin(), joinEvents.end(),
                         [&](const auto &pair) { return pair.first == ev; });
    };
    require(hasEvent(1) && hasEvent(7) && hasEvent(8),
            "join sends START_RAINING(1), RAIN_LEVEL_CHANGE(7), THUNDER_LEVEL_CHANGE(8)");

    // Tick weather down to clear -> emits STOP_RAINING(2), RAIN_LEVEL_CHANGE(7), THUNDER_LEVEL_CHANGE(8).
    netWorld.setWeatherParameters(6000, 0, false, false);
    std::vector<std::uint8_t> tickEvents;
    for (int i = 0; i < 80; ++i) {
      netWorld.tick();
      for (const auto &framed : session.takeOutput()) {
        net::Bytes copy = framed;
        auto body = net::popFrame(copy);
        if (!body)
          continue;
        net::Reader r(*body);
        if (r.varInt() == gameEventId)
          tickEvents.push_back(r.u8());
      }
    }
    require(std::find(tickEvents.begin(), tickEvents.end(), 2) !=
                    tickEvents.end() &&
                std::find(tickEvents.begin(), tickEvents.end(), 7) !=
                    tickEvents.end() &&
                std::find(tickEvents.begin(), tickEvents.end(), 8) !=
                    tickEvents.end(),
            "weather transition emits STOP_RAINING(2), RAIN_LEVEL_CHANGE(7), THUNDER_LEVEL_CHANGE(8)");
  }
#else
  (void)protocolDir;
#endif
}

void testTickChunksPrecipitationLoadUnloadRefresh() {
  World world(-64, 320);
  world.rules.randomTickSpeed = 1;
  world.setWeatherParameters(0, 6000, true, false);
  // Ramp rainLevel > 0.2 so isRaining() is true, or set directly via setRainLevel.
  world.setRainLevel(1.0f);
  require(world.isRaining(), "rainLevel 1.0 makes world.isRaining() true");

  std::vector<std::pair<int, int>> visitedChunks;
  world.observers().blockTickPositionReady = [&](Pos p) {
    visitedChunks.emplace_back(p.x >> 4, p.z >> 4);
    return true;
  };

  auto packKey = [](int cx, int cz) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
           static_cast<std::uint32_t>(cz);
  };
  auto expectSortedOrder = [&](std::vector<std::pair<int, int>> expected,
                               const char *msg) {
    std::sort(expected.begin(), expected.end(), [&](const auto &a, const auto &b) {
      return packKey(a.first, a.second) < packKey(b.first, b.second);
    });
    visitedChunks.clear();
    world.tick();
    require(visitedChunks == expected, msg);
  };

  world.loadChunk(1, 0);
  world.loadChunk(0, 0);
  expectSortedOrder({{1, 0}, {0, 0}},
                    "initial load visits sorted chunks");
  // Repeat tick without load/unload -> uses cached sorted list identically.
  expectSortedOrder({{1, 0}, {0, 0}},
                    "steady tick reuses cached sorted chunk list");

  // Load another chunk -> revision changes -> list refreshes in key order.
  world.loadChunk(-1, 0);
  expectSortedOrder({{1, 0}, {0, 0}, {-1, 0}},
                    "chunk load refreshes cached precipitation chunk list");

  // Unload middle chunk -> revision changes -> unloaded chunk disappears.
  world.unloadChunk(0, 0);
  expectSortedOrder({{1, 0}, {-1, 0}},
                    "chunk unload removes chunk from cached precipitation list");

  // Reload chunk -> revision changes -> chunk reappears.
  world.loadChunk(0, 0);
  expectSortedOrder({{1, 0}, {0, 0}, {-1, 0}},
                    "chunk reload restores chunk in cached precipitation list");
}

// Batch 1 A4：`tickChunks` 的降水刻必须遍历区块 section，而不能只落在世界底部。
//
// 对照 `ServerLevel.tickChunk`（26.1）的 `iceandsnow` 段：
//   for (int i = 0; i < tickSpeed; i++)
//     if (random.nextInt(48) == 0)
//       tickPrecipitation(getBlockRandomPos(minX, 0, minZ, 15));
// `Level.getBlockRandomPos(xo, yo, zo, yMask)` =
//   `(xo + (val & 15), yo + (val >> 16 & yMask), zo + (val >> 8 & 15))`；
// 高度只作为 0..15 的相对偏移给出，真实取样高度由 `tickPrecipitation` 内部的
// `getHeightmapPos(MOTION_BLOCKING, pos)` 决定。历史实现把打包索引的 Y 位
// （`(blockIdx >> 8) & 15`）当成绝对 Y，导致取样永远落在 `minY_ .. minY_+15`。
//
// 这个测试在 y = 200 放置可积雪表面，并断言降水刻确实发生在该高度。
// Batch 3 C3: proves tickPrecipitation never reads the passed Y; the
// sampling height always comes from the MOTION_BLOCKING heightmap.
void testTickPrecipitationIgnoresPassedY() {
  World w(-64, 320);
  w.loadChunk(5, 5);
  setChunkUniformBiome(w, 5, 5, "minecraft:snowy_plains");
  w.setWeatherParameters(0, 6000, true, false);
  w.setRainLevel(1.0f);
  w.rules.maxSnowAccumulationHeight = 3;
  for (int x = 80; x < 96; ++x)
    for (int z = 80; z < 96; ++z)
      w.setBlock({x, 200, z}, Blocks::STONE.defaultState(), 0);
  w.tickPrecipitation({80, -60, 80});
  const bool lowY = w.getBlock({80, 201, 80}).is(Blocks::SNOW);
  w.setBlock({80, 201, 80}, Blocks::AIR.defaultState(), 0);
  w.tickPrecipitation({80, 300, 80});
  const bool highY = w.getBlock({80, 201, 80}).is(Blocks::SNOW);
  require(lowY && highY,
          "tickPrecipitation ignores the passed Y (heightmap-driven)");
}

void testTickChunksPrecipitationSamplesHighSections() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  setChunkUniformBiome(world, 0, 0, "minecraft:snowy_plains");
  world.setWeatherParameters(0, 6000, true, false);
  world.setRainLevel(1.0f);
  require(world.isRaining(), "rainLevel 1.0 makes world.isRaining() true");
  world.rules.maxSnowAccumulationHeight = 3;

  // 在 y = 200 铺一层石头作为雪的支撑面。
  const int kSurfaceY = 200;
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, kSurfaceY, z}, Blocks::STONE.defaultState(), 0);

  require(world.getHeight(HeightmapType::MotionBlocking, 0, 0) == kSurfaceY + 1,
          "heightmap reports the y=200 surface");

  // 直接调用 tickPrecipitation 也应作用于 y=200（高度图取样已经正确）。
  world.tickPrecipitation({0, 0, 0});
  require(world.getBlock({0, kSurfaceY + 1, 0}).is(Blocks::SNOW),
          "direct tickPrecipitation snows on the y=200 surface");

  // 清空后改用 tickChunks 驱动：修复后随机刻必须能命中 y >= 200 的 section。
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, kSurfaceY + 1, z}, Blocks::AIR.defaultState(), 0);

  bool sawHighSection = false;
  for (int i = 0; i < 4000 && !sawHighSection; ++i) {
    world.tick();
    for (int x = 0; x < 16 && !sawHighSection; ++x)
      for (int z = 0; z < 16 && !sawHighSection; ++z)
        if (world.getBlock({x, kSurfaceY + 1, z}).is(Blocks::SNOW))
          sawHighSection = true;
  }
  require(sawHighSection,
          "tickChunks precipitation reaches a y=200 surface (A4 bug fix)");

  // 反证：世界底部（y = minY..minY+15）不应再被无条件写入雪。
  // 那里没有支撑面，所以即使被采样也不会生成雪；此处只断言高度图取样点确实在 200。
  require(world.getHeight(HeightmapType::MotionBlocking, 8, 8) == kSurfaceY + 1,
          "heightmap still reports y=200 after ticking");
}
} // namespace

int main(int argc, char **argv) {
  try {
    const std::filesystem::path protocolDir =
        argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path{};
    const std::filesystem::path scratchDir =
        argc > 2 ? std::filesystem::path(argv[2])
                 : std::filesystem::temp_directory_path() / "redstone-weather-tests";
    testFreshWorldStaysClear();
    testWeatherTransitionsSkyDarkenAndDimensions();
    testIsRainingAtAndFarmland();
    testTickPrecipitationIceSnowAndCauldron();
    testLevelDatWeatherPersistence(scratchDir);
    testWeatherAndGameruleCommands(protocolDir);
    testTickChunksPrecipitationLoadUnloadRefresh();
    testTickChunksPrecipitationSamplesHighSections();
  testTickPrecipitationIgnoresPassedY();
    std::cout << "weather tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "weather test failed: " << e.what() << '\n';
    return 1;
  }
}
