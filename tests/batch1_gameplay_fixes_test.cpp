#include "tuff/world/entity/entity.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/mob/allay.hpp"
#include "tuff/world/entity/mob/piglin.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_nbt_codec.hpp"
#include "tuff/world/item/item_special_use.hpp"
#include "tuff/world/item/item_wire_codec.hpp"
#include "tuff/world/item/recipe.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error("batch1_gameplay_fixes_test failed: " + msg);
}

struct CapturedPacket {
  int id = -1;
  Bytes payload;
};

std::vector<CapturedPacket> drainPackets(Session &session) {
  std::vector<CapturedPacket> out;
  for (auto &bytes : session.takeOutput()) {
    auto body = popFrame(bytes);
    require(body.has_value() && bytes.empty(), "valid framed output packet");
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

void setCreativeSlot(Session &session, const ProtocolData &data, int slot,
                     const ItemStack &stack) {
  Writer w;
  w.i16(static_cast<std::int16_t>(slot));
  writeItemStack(w, data.registry, stack);
  session.receive(
      frame(data.packet("play", "serverbound", "set_creative_mode_slot"),
            w.data));
}

void sendPlayerAction(Session &session, const ProtocolData &data, int action,
                      Pos pos, int sequence = 1) {
  Writer w;
  w.varInt(action);
  w.position(pos);
  w.u8(1);
  w.varInt(sequence);
  session.receive(
      frame(data.packet("play", "serverbound", "player_action"), w.data));
}

void buildFloor(World &world, int minCx, int maxCx, int minCz, int maxCz,
                const BlockState &floorState, int y = 63) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int x = cx * 16; x < cx * 16 + 16; ++x) {
        for (int z = cz * 16; z < cz * 16 + 16; ++z) {
          world.rawSetBlock({x, y, z}, floorState);
        }
      }
      world.primeHeightmaps(cx, cz);
    }
  }
}

void setChunkBiome(World &world, int cx, int cz, const char *biomeId) {
  for (int sy = world.minY() >> 4; sy <= (world.maxY() - 1) >> 4; ++sy) {
    world.setSectionBiomes(cx, sy, cz, makeUniformSectionBiomes(biomeId));
  }
}

// ---------------------------------------------------------------------------
// 1. Special crafting recipes preserve typed components end-to-end
// ---------------------------------------------------------------------------
void testSpecialRecipesTypedComponents(const ProtocolData &data) {
  const RecipeRegistry &reg = defaultRecipeRegistry();

  // 1a. BookCloning from editBookItem (typed writtenBookContent)
  {
    ItemStack book = itemStack(Items::WRITABLE_BOOK, 1);
    require(editBookItem(book, {"Page one", "Page two"}, "Tuff Guide", "Alex"),
            "editBookItem signs writable book");
    require(book.is(Items::WRITTEN_BOOK) && book.components &&
                book.components->has(ComponentId::WrittenBookContent),
            "signed book carries typed writtenBookContent");

    std::array<ItemStack, 4> grid{
        book,
        itemStack(Items::WRITABLE_BOOK, 1),
        itemStack(Items::WRITABLE_BOOK, 1),
        {},
    };
    const auto match = reg.matchCrafting(2, 2, grid);
    require(match.has_value() &&
                match->kind == RecipeKind::CraftingSpecialBookCloning,
            "signed written book matches book cloning recipe");
    require(match->result.is(Items::WRITTEN_BOOK) && match->result.count == 2,
            "cloned book output count matches blank book count");
    require(match->result.components &&
                match->result.components->has(ComponentId::WrittenBookContent),
            "cloned book preserves typed writtenBookContent");
    const WrittenBookContent &wb =
        *match->result.components->get<ComponentId::WrittenBookContent>();
    require(wb.title == "Tuff Guide" && wb.author == "Alex" &&
                wb.generation == 1 && wb.pages.size() == 2 &&
                wb.pages[0] == "Page one" && wb.pages[1] == "Page two",
            "cloned book bumps generation to 1 and keeps content");

    Writer wireW;
    writeItemStack(wireW, data.registry, match->result);
    Reader wireR(wireW.data);
    const ItemStack wireBack = readItemStack(wireR, data.registry);
    require(wireR.empty() && wireBack == match->result,
            "cloned written book survives wire round-trip");

    const auto nbtBack = decodeItemStackNbt(encodeItemStackNbt(match->result, true));
    require(nbtBack.has_value() && nbtBack->components &&
                nbtBack->components->get<ComponentId::WrittenBookContent>() && *nbtBack->components->get<ComponentId::WrittenBookContent>() == wb,
            "cloned written book survives NBT round-trip");
  }

  // 1b. MapExtending from emptyMapUse / withItemMapId (typed mapId)
  {
    World world;
    const int mapId = world.allocateMapId(
        MapItemSavedData::createFresh(0, 0, 0, true, false, "minecraft:overworld"));
    ItemStack filledMap = withItemMapId(itemStack(Items::FILLED_MAP, 1), mapId);

    std::array<ItemStack, 9> grid{
        itemStack(Items::PAPER, 1), itemStack(Items::PAPER, 1),
        itemStack(Items::PAPER, 1), itemStack(Items::PAPER, 1),
        filledMap,                  itemStack(Items::PAPER, 1),
        itemStack(Items::PAPER, 1), itemStack(Items::PAPER, 1),
        itemStack(Items::PAPER, 1),
    };
    const auto match = reg.matchCrafting(3, 3, grid, &world);
    require(match.has_value() &&
                match->kind == RecipeKind::CraftingSpecialMapExtending,
            "fresh filled map with typed mapId matches map extending");
    require(match->result.components && match->result.components->get<ComponentId::MapId>() && *match->result.components->get<ComponentId::MapId>() == mapId,
            "extended map preserves typed mapId");
    require(match->result.components->getExtra(
                "minecraft:map_post_processing") &&
            match->result.components->getExtra(
                "minecraft:map_post_processing")
                    ->asNumber() == 1,
            "extended map sets map_post_processing=scale");

    Writer wireW;
    writeItemStack(wireW, data.registry, match->result);
    Reader wireR(wireW.data);
    const ItemStack wireBack = readItemStack(wireR, data.registry);
    require(wireR.empty() && wireBack.components &&
                wireBack.components->get<ComponentId::MapId>() && *wireBack.components->get<ComponentId::MapId>() == mapId,
            "extended map preserves typed mapId across wire codec");
  }

  // 1c. FireworkStar -> FireworkStarFade -> FireworkRocket -> FireworkRocketEntity
  {
    std::array<ItemStack, 9> starGrid{
        itemStack(Items::GUNPOWDER, 1), itemStack(Items::RED_DYE, 1),
        itemStack(Items::FIRE_CHARGE, 1), itemStack(Items::DIAMOND, 1),
        itemStack(Items::GLOWSTONE_DUST, 1), {}, {}, {}, {},
    };
    const auto starMatch = reg.matchCrafting(3, 3, starGrid);
    require(starMatch.has_value() &&
                starMatch->kind == RecipeKind::CraftingSpecialFireworkStar,
            "firework star crafting matches");
    require(starMatch->result.components &&
                starMatch->result.components->has(ComponentId::FireworkExplosion),
            "crafted firework star carries typed fireworkExplosion");
    const FireworkExplosionData &starExp =
        *starMatch->result.components->get<ComponentId::FireworkExplosion>();
    require(starExp.shape == 1 && starExp.colors.size() == 1 &&
                starExp.colors[0] == 11743532 && starExp.hasTrail &&
                starExp.hasTwinkle,
            "crafted firework star encodes large_ball, red, trail, twinkle");

    std::array<ItemStack, 4> fadeGrid{
        starMatch->result,
        itemStack(Items::LIME_DYE, 1),
        {},
        {},
    };
    const auto fadeMatch = reg.matchCrafting(2, 2, fadeGrid);
    require(fadeMatch.has_value() &&
                fadeMatch->kind == RecipeKind::CraftingSpecialFireworkStarFade,
            "firework star fade matches");
    require(fadeMatch->result.components &&
                fadeMatch->result.components->has(ComponentId::FireworkExplosion),
            "faded firework star keeps typed fireworkExplosion");
    const FireworkExplosionData &fadedExp =
        *fadeMatch->result.components->get<ComponentId::FireworkExplosion>();
    require(fadedExp.shape == 1 && fadedExp.colors == starExp.colors &&
                fadedExp.fadeColors == std::vector<std::int32_t>{4312372} &&
                fadedExp.hasTrail && fadedExp.hasTwinkle,
            "faded firework star preserves properties and sets fadeColors");

    std::array<ItemStack, 4> rocketGrid{
        itemStack(Items::PAPER, 1),
        itemStack(Items::GUNPOWDER, 1),
        itemStack(Items::GUNPOWDER, 1),
        fadeMatch->result,
    };
    const auto rocketMatch = reg.matchCrafting(2, 2, rocketGrid);
    require(rocketMatch.has_value() &&
                rocketMatch->kind == RecipeKind::CraftingSpecialFireworkRocket,
            "firework rocket crafting matches");
    require(rocketMatch->result.components &&
                rocketMatch->result.components->has(ComponentId::Fireworks),
            "crafted firework rocket carries typed fireworks");
    const FireworksData &fw = *rocketMatch->result.components->get<ComponentId::Fireworks>();
    require(fw.flightDuration == 2 && fw.explosions.size() == 1 &&
                fw.explosions[0] == fadedExp,
            "crafted firework rocket preserves flightDuration=2 and star");

    World world;
    world.setSeed(12345);
    FireworkRocketEntity entity(world, Vec3{0.5, 64.0, 0.5}, rocketMatch->result);
    // 10 * (1 + flightDuration=2) + nextInt(6) + nextInt(7) => [30, 41]
    require(entity.lifetime >= 30 && entity.lifetime <= 41,
            "FireworkRocketEntity reads typed flightDuration=2 from crafted rocket");

    Writer wireW;
    writeItemStack(wireW, data.registry, rocketMatch->result);
    Reader wireR(wireW.data);
    const ItemStack wireBack = readItemStack(wireR, data.registry);
    require(wireR.empty() && wireBack == rocketMatch->result,
            "crafted firework rocket survives wire round-trip");
  }
}

// ---------------------------------------------------------------------------
// 2. RaidOmen waits 600 ticks (remainingDuration == 1) before triggering raid
// ---------------------------------------------------------------------------
void testRaidOmen30SecondCountdown() {
  World world;
  world.rules.spawnMobs = false;
  world.setDifficulty(Difficulty::Easy);
  buildFloor(world, -1, 1, -1, 1, Blocks::STONE.defaultState());
  world.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
  require(world.isVillage(Pos{0, 64, 0}), "village POI active");

  auto player =
      std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "OmenTester");
  player->spectator = false;
  player->creative = false;
  world.addEntity(player);

  player->addEffect(MobEffectInstance{MobEffectId::BadOmen, 200, 1});
  world.tick();
  require(!player->hasEffect(MobEffectId::BadOmen),
          "BadOmen converts to RaidOmen in village");
  const MobEffectInstance *ro = player->getEffect(MobEffectId::RaidOmen);
  require(ro != nullptr && ro->duration == 600 && ro->amplifier == 1,
          "RaidOmen starts at 600 ticks");
  require(world.raids().activeRaidCount() == 0,
          "Raid must not trigger immediately when BadOmen converts");

  // Tick 599 times: RaidOmen ticks from 600 down to 1, still must not trigger yet
  // until the tick where duration == 1 is processed.
  for (int t = 0; t < 599; ++t) {
    world.tick();
    require(world.raids().activeRaidCount() == 0,
            "Raid must not trigger before RaidOmen reaches duration == 1");
  }
  ro = player->getEffect(MobEffectId::RaidOmen);
  require(ro != nullptr && ro->duration == 1,
          "After 599 RaidOmen ticks, remaining duration is 1");

  // On tick 600 (duration == 1 at effect tick), createOrExtendRaid fires.
  world.tick();
  require(world.raids().activeRaidCount() == 1,
          "Raid triggers on tick 600 when remainingDuration == 1");
  require(!player->hasEffect(MobEffectId::RaidOmen),
          "RaidOmen removed after triggering raid");
  require(!player->raidOmenPosition().has_value(),
          "raidOmenPosition cleared after triggering raid");

  // Also verify End villages can trigger raids via RaidOmen (S4D-P1-9).
  {
    World endWorld(endDimensionType(), 1000000, "minecraft:the_end");
    endWorld.rules.spawnMobs = false;
    endWorld.setDifficulty(Difficulty::Easy);
    buildFloor(endWorld, -1, 1, -1, 1, Blocks::STONE.defaultState());
    endWorld.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
    require(endWorld.isVillage(Pos{0, 64, 0}), "End village POI active");

    auto endPlayer = std::make_shared<ServerPlayer>(
        endWorld, Vec3{0.5, 64.0, 0.5}, "EndOmenTester");
    endPlayer->spectator = false;
    endPlayer->creative = false;
    endWorld.addEntity(endPlayer);

    endPlayer->addEffect(MobEffectInstance{MobEffectId::BadOmen, 200, 0});
    endWorld.tick();
    require(endPlayer->hasEffect(MobEffectId::RaidOmen),
            "BadOmen converts to RaidOmen in End village");
    for (int t = 0; t < 600; ++t)
      endWorld.tick();
    require(endWorld.raids().activeRaidCount() == 1,
            "End village triggers raid when RaidOmen expires");
  }
}

// ---------------------------------------------------------------------------
// 3. BlockTicking (level <= 32) vs EntityTicking (level <= 31) chunk gating
// ---------------------------------------------------------------------------
void testBlockTickingVsEntityTickingBoundary() {
  // 3a. Precipitation (ice/snow) runs on BlockTicking (level <= 32), not gated on EntityTicking.
  World world;
  world.setSeed(777);
  buildFloor(world, 0, 2, 0, 0, Blocks::STONE.defaultState());
  setChunkBiome(world, 0, 0, "minecraft:snowy_plains");
  setChunkBiome(world, 1, 0, "minecraft:snowy_plains");
  setChunkBiome(world, 2, 0, "minecraft:snowy_plains");

  // Chunk (0,0): level 33 (neither BlockTicking nor EntityTicking)
  // Chunk (1,0): level 32 (BlockTicking only, NOT EntityTicking)
  // Chunk (2,0): level 31 (EntityTicking)
  world.observers().blockTickPositionReady = [](Pos p) {
    const int cx = p.x >> 4;
    return (cx == 1 || cx == 2) && (p.z >> 4) == 0;
  };
  world.observers().entityTickPositionReady = [](Pos p) {
    return (p.x >> 4) == 2 && (p.z >> 4) == 0;
  };

  world.setWeatherParameters(0, 6000, true, true);
  world.setRainLevel(1.0f);
  world.setThunderLevel(1.0f);
  world.rules.randomTickSpeed = 200;

  for (int i = 0; i < 6; ++i)
    world.tick();

  int chunk0Snow = 0;
  int chunk1Snow = 0;
  int chunk2Snow = 0;
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      if (world.getBlock({x, 64, z}).is(Blocks::SNOW))
        ++chunk0Snow;
      if (world.getBlock({16 + x, 64, z}).is(Blocks::SNOW))
        ++chunk1Snow;
      if (world.getBlock({32 + x, 64, z}).is(Blocks::SNOW))
        ++chunk2Snow;
    }
  }
  require(chunk0Snow == 0, "non-BlockTicking chunk (0,0) gets no precipitation");
  require(chunk1Snow == 0,
          "BlockTicking-only chunk (1,0) gets no precipitation (Java 26.1 requires EntityTicking, S3A-R-P0-1)");
  require(chunk2Snow > 0, "EntityTicking chunk (2,0) gets precipitation");

  // 3b. Random block ticks require EntityTicking (level <= 31) in Java 26.1
  // (ChunkMap.forEachBlockTickingChunk -> DistanceManager.forEachEntityTickingChunk).
  World rtWorld;
  buildFloor(rtWorld, 0, 1, 0, 0, Blocks::STONE.defaultState());
  rtWorld.setBlock({1, 64, 1}, Blocks::ICE.defaultState(), 3);
  rtWorld.setBlock({17, 64, 1}, Blocks::ICE.defaultState(), 3);
  rtWorld.rules.randomTickSpeed = 20;
  rtWorld.observers().entityTickPositionReady = [](Pos) { return false; };

  // First: blockTickPositionReady=false everywhere -> 0 chunks visited.
  rtWorld.observers().blockTickPositionReady = [](Pos) { return false; };
  rtWorld.diagnostics().randomTickStats.reset();
  rtWorld.tick();
  require(rtWorld.diagnostics().randomTickStats.chunksVisited == 0,
          "non-BlockTicking chunks skip random block ticks");

  // Next: chunk (1,0) is BlockTicking-only (EntityTicking false) -> 0 chunks visited.
  rtWorld.observers().blockTickPositionReady = [](Pos p) {
    return (p.x >> 4) == 1 && (p.z >> 4) == 0;
  };
  rtWorld.diagnostics().randomTickStats.reset();
  for (int i = 0; i < 4; ++i)
    rtWorld.tick();
  require(rtWorld.diagnostics().randomTickStats.chunksVisited == 0,
          "BlockTicking-only chunk (1,0) skips random block ticks when EntityTicking is false");

  // Finally: chunk (1,0) is both BlockTicking and EntityTicking -> 1 chunk visited per tick.
  rtWorld.observers().entityTickPositionReady = [](Pos p) {
    return (p.x >> 4) == 1 && (p.z >> 4) == 0;
  };
  rtWorld.diagnostics().randomTickStats.reset();
  for (int i = 0; i < 4; ++i)
    rtWorld.tick();
  require(rtWorld.diagnostics().randomTickStats.chunksVisited == 4,
          "EntityTicking chunk (1,0) executes random block ticks");

  // 3c. Thunder still requires EntityTicking (level <= 31) and a non-spectator
  //     player within 128 horizontal blocks (S4D-P1-6); skipped on BlockTicking-only chunk (1,0).
  World thunderWorld;
  buildFloor(thunderWorld, 1, 2, 0, 0, Blocks::STONE.defaultState());
  thunderWorld.setWeatherParameters(0, 6000, true, true);
  thunderWorld.setRainLevel(1.0f);
  thunderWorld.setThunderLevel(1.0f);
  thunderWorld.rules.randomTickSpeed = 0;
  auto nearbyPlayer = std::make_shared<ServerPlayer>(
      thunderWorld, Vec3{32.0, 65.0, 8.0}, "ThunderTester");
  nearbyPlayer->spectator = false;
  thunderWorld.addEntity(nearbyPlayer);
  thunderWorld.observers().blockTickPositionReady = [](Pos p) {
    const int cx = p.x >> 4;
    return (cx == 1 || cx == 2) && (p.z >> 4) == 0;
  };
  thunderWorld.observers().entityTickPositionReady = [](Pos p) {
    return (p.x >> 4) == 2 && (p.z >> 4) == 0;
  };
  std::uint64_t strikeSeed = 1;
  while (true) {
    Random probe(strikeSeed);
    if (probe.nextInt(100000) == 0)
      break;
    ++strikeSeed;
  }
  thunderWorld.setSeed(strikeSeed);
  thunderWorld.tick();
  int lightningInChunk1 = 0;
  int lightningInChunk2 = 0;
  for (const auto &e : thunderWorld.entities) {
    if (e && e->typeName() == "minecraft:lightning_bolt") {
      const int cx = static_cast<int>(std::floor(e->position.x)) >> 4;
      if (cx == 1)
        ++lightningInChunk1;
      else if (cx == 2)
        ++lightningInChunk2;
    }
  }
  require(lightningInChunk1 == 0,
          "BlockTicking-only chunk (1,0) must not run tickThunder");
  require(lightningInChunk2 == 1,
          "EntityTicking chunk (2,0) runs tickThunder");
}

// ---------------------------------------------------------------------------
// 4. Mining speed (Haste, ConduitPower, MiningFatigue, air/water) & delayed destroy
// ---------------------------------------------------------------------------
void testPlayerDropDelay(const ProtocolData &data) {
  World world;
  buildFloor(world, 0, 0, 0, 0, Blocks::STONE.defaultState());
  ServerOptions opts;
  opts.spawn = {5.5, 64.0, 2.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  AdvancementRegistry registry;
  std::string error;
  require(registry.loadSingleJson("test:collector", R"({
    "criteria":{"caught":{"trigger":"minecraft:thrown_item_picked_up_by_player",
      "conditions":{"item":{"items":"minecraft:apple","count":1},
                    "entity":{"type":"minecraft:player"}}}}})", &error), error);
  require(registry.loadSingleJson("test:source", R"({
    "criteria":{"caught":{"trigger":"minecraft:thrown_item_picked_up_by_entity",
      "conditions":{"item":{"items":"minecraft:apple"},
                    "entity":{"type":"minecraft:player"}}}}})", &error), error);
  require(registry.loadSingleJson("test:wrong", R"({
    "criteria":{"caught":{"trigger":"minecraft:thrown_item_picked_up_by_player",
      "conditions":{"entity":{"type":"minecraft:allay"}}}}})", &error), error);
  SessionProgression prog(registry);
  auto &board = world.scoreboard();
  require(board.addObjective("taken", "minecraft.picked_up:minecraft.apple", "taken") &&
              board.addObjective("toss", "minecraft.dropped:minecraft.apple", "toss") &&
              board.addObjective("drops", "minecraft.custom:minecraft.drop", "drops"),
          "register stat objectives");
  Session session(world, data, opts);
  session.setProgression(&prog);
  joinPlayer(session, data, "Dropper");
  auto player = session.playerEntity();
  require(player != nullptr, "dropper joined");
  setCreativeSlot(session, data, 36, itemStack(Items::APPLE, 4));
  session.setGameMode(0);
  auto lastDrop = [&](int count) {
    auto *item = dynamic_cast<ItemEntity *>(world.entities.back().get());
    require(item && item->item.is(Items::APPLE) && item->item.count == count,
            "manual drop stack");
    require(item->pickupDelay == 40 && item->thrower == player->uuid &&
                !item->owner,
            "hand throw sets 40 GT delay and thrower without reserving pickup");
    return item;
  };

  player->yaw = player->pitch = 0;
  sendPlayerAction(session, data, 4, {});
  auto *one = lastDrop(1);
  require(one->deltaMovement.z > 0.27, "Q throws forward");
  for (int i = 0; i < 39; ++i)
    one->tick(world);
  one->playerTouch(world, *player);
  require(one->pickupDelay == 1 && !one->isRemoved() &&
              session.inventory()[0].count == 3,
          "cannot pick up on item tick 39");
  require(!prog.advancements().isDone("test:source") &&
              !prog.advancements().isDone("test:collector"),
          "blocked pickup cannot trigger advancements");
  one->tick(world);
  one->playerTouch(world, *player);
  require(prog.advancements().isDone("test:source") &&
              prog.advancements().isDone("test:collector") &&
              !prog.advancements().isDone("test:wrong"),
          "self pickup matches both item and entity predicates");
  require(one->pickupDelay == 0 && one->isRemoved() &&
              session.inventory()[0].count == 4,
          "can pick up after item tick 40");

  session.setGameMode(3);
  sendPlayerAction(session, data, 3, {}, 2);
  require(session.inventory()[0].count == 4, "spectator cannot drop items");
  session.setGameMode(0);
  sendPlayerAction(session, data, 3, {}, 3);
  lastDrop(4);
  require(session.inventory()[0].empty(), "Ctrl+Q removes whole stack");
  session.setGameMode(1);
  setCreativeSlot(session, data, -1, itemStack(Items::APPLE, 2));
  lastDrop(2);
  auto score = [&](const char *objective) {
    auto *entry = board.getPlayerScoreInfo("Dropper", objective);
    return entry ? entry->value : -1;
  };
  require(prog.stats().getValue(StatCategory::Dropped, "minecraft:apple") == 7 &&
              prog.stats().getValue(StatCategory::Custom, "minecraft:drop") == 3 &&
              score("toss") == 7 && score("drops") == 3 && score("taken") == 1,
          "per-item stats, drop actions and score objectives");

  setCreativeSlot(session, data, 36, itemStack(Items::APPLE, 60));
  setCreativeSlot(session, data, 38, itemStack(Items::APPLE, 63));
  setCreativeSlot(session, data, 45, itemStack(Items::APPLE, 62));
  Writer select;
  select.i16(2);
  session.receive(frame(data.packet("play", "serverbound", "set_carried_item"),
                        select.data));
  session.setGameMode(0);
  auto pickup = [&](int count) {
    auto drop = std::make_shared<ItemEntity>(
        world, opts.spawn, itemStack(Items::APPLE, count), Vec3{});
    world.addEntity(drop);
    drop->playerTouch(world, *player);
    return drop;
  };
  require(pickup(2)->isRemoved() && session.inventory()[2].count == 64 &&
              session.inventory()[40].count == 63 && session.inventory()[0].count == 60,
          "selected slot before offhand before other inventory slots");
  require(pickup(4)->isRemoved() && session.inventory()[40].count == 64 &&
              session.inventory()[0].count == 63,
          "remaining items move from offhand to inventory");
  session.setGameMode(1);
  for (int slot = 1; slot < 36; ++slot)
    setCreativeSlot(session, data, slot < 9 ? slot + 36 : slot,
                    itemStack(Items::STONE, 64));
  session.setGameMode(0);
  auto partial = pickup(5);
  require(!partial->isRemoved() && partial->item.count == 4 &&
              session.inventory()[0].count == 64 && score("taken") == 7,
          "partial survival insertion keeps remainder without take notification");
  partial->playerTouch(world, *player);
  require(!partial->isRemoved() && score("taken") == 7,
          "full survival inventory rejects remainder");
  session.setGameMode(1);
  partial->playerTouch(world, *player);
  require(partial->isRemoved() && session.inventory()[0].count == 64 &&
              score("taken") == 11 &&
              prog.stats().getValue(StatCategory::PickedUp, "minecraft:apple") == 11,
          "full creative inventory consumes and awards only the remaining four");

  world.spawnItemAt(opts.spawn, itemStack(Items::APPLE, 1));
  auto *ordinary = dynamic_cast<ItemEntity *>(world.entities.back().get());
  require(ordinary && ordinary->pickupDelay == 10 && !ordinary->thrower,
          "ordinary world drops retain default delay");
}

void testFishingProgression(const ProtocolData &data) {
  World world;
  buildFloor(world, 0, 0, 0, 0, Blocks::STONE.defaultState());
  ServerOptions opts;
  opts.spawn = {5.5, 64.0, 2.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  auto registry = AdvancementRegistry::createBuiltinVanilla();
  std::string error;
  auto criterion = [&](const char *id, const char *conditions) {
    std::string json = R"({"criteria":{"catch":{"trigger":"minecraft:fishing_rod_hooked","conditions":)";
    json += conditions;
    json += "}}}";
    require(registry.loadSingleJson(id, json, &error), error);
  };
  criterion("test:hooked", R"({"entity":{"type":"minecraft:item"},
      "rod":{"items":"minecraft:fishing_rod"},"item":{"items":"minecraft:cod","count":4}})");
  criterion("test:bobber", R"({"entity":{"type":"minecraft:fishing_bobber"}})");
  criterion("test:loot", R"({"entity":{"type_specific":{"type":"minecraft:fishing_hook","in_open_water":true}},
      "item":{"items":"minecraft:salmon","count":3}})");
  criterion("test:closed", R"({"entity":{"type_specific":{"type":"minecraft:fishing_hook","in_open_water":false}}})");
  criterion("test:wrong_rod", R"({"rod":{"items":"minecraft:stick"}})");
  SessionProgression prog(registry);
  auto &board = world.scoreboard();
  require(board.addObjective("fish", "minecraft.custom:minecraft.fish_caught", "fish"),
          "register fishing objective");
  Session session(world, data, opts);
  session.setProgression(&prog);
  joinPlayer(session, data, "Angler");
  auto player = session.playerEntity();
  require(player && player->onFishingRodHooked, "angler joined");
  setCreativeSlot(session, data, 36, itemStack(Items::FISHING_ROD, 1));
  session.setGameMode(0);
  int seq = 0;
  auto use = [&] {
    Writer u;
    u.varInt(0);
    u.varInt(++seq);
    u.f32(0.0f);
    u.f32(0.0f);
    session.receive(frame(data.packet("play", "serverbound", "use_item"), u.data));
  };
  auto cast = [&] {
    use();
    auto *hook = dynamic_cast<FishingHook *>(world.entities.back().get());
    require(hook && player->fishingHookId == hook->id, "cast fishing rod");
    return hook;
  };
  auto done = [&](const char *id) { return prog.advancements().isDone(id); };
  auto fish = [&] { return prog.stats().getValue(StatCategory::Custom, "minecraft:fish_caught"); };
  cast();
  use();
  require(!done("test:bobber") && !player->fishingHookId, "empty reel has no trigger");

  auto drop = std::make_shared<ItemEntity>(
      world, opts.spawn, itemStack(Items::COD, 4), Vec3{});
  world.addEntity(drop);
  auto *hook = cast();
  hook->hookedInEntityId = drop->id;
  hook->currentState = FishingHook::State::HookedInEntity;
  use();
  require(done("test:hooked") && done("minecraft:husbandry/fishy_business") &&
              !done("test:bobber") && fish() == 0,
          "hooked item matches the criterion without counting as fishing loot");

  auto loot = std::make_shared<LootTableRegistry>();
  world.setLootTables(loot);
  cast()->nibble = 5;
  use();
  require(done("test:bobber") && !done("test:loot") && fish() == 0,
          "a bite with empty loot still triggers the bobber criterion");
  require(loot->loadSingleJson("minecraft:gameplay/fishing", R"({
    "type":"minecraft:fishing","pools":[
      {"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stick"}]},
      {"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:salmon",
        "functions":[{"function":"minecraft:set_count","count":3}]}]},
      {"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:cod"}]}
    ]})", error), error);
  cast()->nibble = 5;
  use();
  auto *score = board.getPlayerScoreInfo("Angler", "fish");
  require(done("test:loot") && !done("test:closed") && !done("test:wrong_rod"),
          "rod, fishing hook and any rolled stack must match");
  require(fish() == 2 && score && score->value == 2,
          "fish_caught counts fish stacks, not units or non-fish loot");
}

void testThrownItemAdvancements(const ProtocolData &data) {
  World world;
  buildFloor(world, 0, 0, 0, 0, Blocks::STONE.defaultState());
  ServerOptions opts;
  opts.spawn = {5.5, 64.0, 2.5};
  opts.chunks = {{0, 0}};
  opts.spawnPlayerEntity = true;
  auto registry = AdvancementRegistry::createBuiltinVanilla();
  SessionProgression prog(registry);
  Session session(world, data, opts);
  session.setProgression(&prog);
  joinPlayer(session, data, "Trader");
  auto player = session.playerEntity();
  auto allay = std::make_shared<Allay>();
  allay->setPos(opts.spawn);
  world.addEntity(allay);
  auto gift = std::make_shared<ItemEntity>(
      world, opts.spawn, itemStack(Items::APPLE, 1), Vec3{});
  gift->setThrower(allay.get());
  world.addEntity(gift);
  gift->playerTouch(world, *player);
  require(gift->isRemoved() &&
              prog.advancements().isDone("minecraft:husbandry/allay_deliver_item_to_player"),
          "player receives an item thrown by an allay");

  auto trade = [&](bool baby, const Item &currency) {
    auto piglin = std::make_shared<Piglin>();
    piglin->setPos(opts.spawn);
    world.addEntity(piglin);
    piglin->setBaby(baby);
    piglin->ensureAiInitialized();
    auto *drop = player->drop(world, itemStack(currency, 1), false, true);
    require(drop != nullptr, "spawn piglin offer");
    drop->pickupDelay = 0;
    PiglinAi::pickUpItem(world, *piglin, *drop);
    return prog.advancements().isDone("minecraft:nether/distract_piglin");
  };
  require(!trade(true, Items::GOLD_INGOT), "baby piglin excluded");
  require(!trade(false, Items::APPLE), "ordinary food is not piglin loved");
  setCreativeSlot(session, data, 5, itemStack(Items::GOLDEN_HELMET, 1));
  require(!trade(false, Items::GOLD_INGOT), "safe armor excludes distraction");
  setCreativeSlot(session, data, 5, {});
  require(trade(false, Items::GOLD_INGOT), "adult piglin collects thrown gold");
}

void testMiningSpeedAndDelayedDestroy(const ProtocolData &data) {
  const int destructionId =
      data.packet("play", "clientbound", "block_destruction");

  World world;
  buildFloor(world, -1, 1, -1, 1, Blocks::STONE.defaultState());
  const Pos obsBase{4, 64, 4};
  const Pos obsHaste{5, 64, 4};
  const Pos obsConduit{6, 64, 4};
  const Pos obsFatigue{7, 64, 4};
  const Pos obsAir{4, 64, 5};
  const Pos obsWater{5, 64, 5};
  const Pos logDelayed{6, 64, 5};
  for (Pos p : {obsBase, obsHaste, obsConduit, obsFatigue, obsAir, obsWater})
    world.setBlock(p, Blocks::OBSIDIAN.defaultState(), 3);
  world.setBlock(logDelayed, Blocks::OAK_LOG.defaultState(), 3);

  std::vector<Session *> sessions;
  world.observers().blockDestructionObserver =
      [&](int breakerEntityId, Pos pos, int progress) {
        for (Session *s : sessions)
          if (!s->closed())
            s->sendBlockDestruction(breakerEntityId, pos, progress);
      };

  ServerOptions minerOpts;
  minerOpts.spawn = {5.5, 64.0, 2.5};
  minerOpts.chunks = {{0, 0}};
  minerOpts.playerId = 41001;
  minerOpts.spawnPlayerEntity = true;
  Session miner(world, data, minerOpts);
  sessions.push_back(&miner);
  joinPlayer(miner, data, "Miner");
  setCreativeSlot(miner, data, 36, itemStack(Items::DIAMOND_PICKAXE, 1));
  miner.setGameMode(0);
  auto sp = miner.playerEntity();
  require(sp != nullptr, "miner player entity created");
  sp->onGround = true;

  ServerOptions watcherOpts = minerOpts;
  watcherOpts.playerId = 41002;
  Session watcher(world, data, watcherOpts);
  sessions.push_back(&watcher);
  joinPlayer(watcher, data, "Watcher");
  (void)drainPackets(miner);
  (void)drainPackets(watcher);

  auto lastStageOnPos = [&](Pos target) -> int {
    int last = -1;
    for (const auto &p : drainPackets(watcher)) {
      if (p.id == destructionId) {
        Reader r(p.payload);
        (void)r.varInt();
        const Pos pos = r.position();
        const int prog = static_cast<int>(r.u8());
        if (pos == target)
          last = prog;
      }
    }
    return last;
  };

  auto measureStageAfterTicks = [&](Pos target, int ticks) -> int {
    (void)drainPackets(watcher);
    sendPlayerAction(miner, data, 0, target, 1);
    int stage = lastStageOnPos(target);
    for (int i = 0; i < ticks; ++i) {
      world.tick();
      miner.tick();
      watcher.tick();
      const int s = lastStageOnPos(target);
      if (s >= 0)
        stage = s;
    }
    sendPlayerAction(miner, data, 1, target, 2);
    (void)drainPackets(watcher);
    return stage;
  };

  // Baseline diamond pickaxe on obsidian: 8/50/30 = 0.005333/tick -> after 93 ticks (~0.501) => stage 5
  const int baseStage = measureStageAfterTicks(obsBase, 93);
  require(baseStage == 5,
          "baseline obsidian stage at 93 ticks is 5 (got " +
              std::to_string(baseStage) + ")");

  // Haste II (amplifier 1 => 1.4x): 94 * 0.005333 * 1.4 = 0.7019 => stage 7
  sp->addEffect(MobEffectInstance{MobEffectId::Haste, 200, 1});
  const int hasteStage = measureStageAfterTicks(obsHaste, 93);
  require(hasteStage == 7,
          "Haste II speeds up mining to stage 7 (got " +
              std::to_string(hasteStage) + ")");
  sp->removeEffect(MobEffectId::Haste);

  // ConduitPower II (amplifier 1 => 1.4x): stage 7
  sp->addEffect(MobEffectInstance{MobEffectId::ConduitPower, 200, 1});
  const int conduitStage = measureStageAfterTicks(obsConduit, 93);
  require(conduitStage == 7,
          "ConduitPower II matches Haste II speed (got " +
              std::to_string(conduitStage) + ")");
  sp->removeEffect(MobEffectId::ConduitPower);

  // Mining Fatigue I (amplifier 0 => 0.3x): 94 * 0.005333 * 0.3 = 0.1504 => stage 1
  sp->addEffect(MobEffectInstance{MobEffectId::MiningFatigue, 200, 0});
  const int fatigueStage = measureStageAfterTicks(obsFatigue, 93);
  require(fatigueStage == 1,
          "Mining Fatigue I slows mining to stage 1 (got " +
              std::to_string(fatigueStage) + ")");
  sp->removeEffect(MobEffectId::MiningFatigue);

  // Off-ground (/ 5.0f): 94 * 0.005333 / 5 = 0.1003 => stage 1
  sp->onGround = false;
  const int airStage = measureStageAfterTicks(obsAir, 93);
  require(airStage == 1,
          "off-ground penalty slows mining by 5x (got " +
              std::to_string(airStage) + ")");
  sp->onGround = true;

  // Underwater without Aqua Affinity (/ 5.0f): submerge eyes with water,
  // keeping water contained so it doesn't push the player off-ground afterwards.
  const Pos eyeBlock{static_cast<int>(std::floor(sp->position.x)),
                     static_cast<int>(std::floor(sp->position.y + sp->eyeHeight())),
                     static_cast<int>(std::floor(sp->position.z))};
  world.rawSetBlock(eyeBlock, Blocks::WATER.defaultState());
  sp->baseTick(world);
  require(sp->isEyeInWater() && sp->onGround,
          "player eyes submerged in water while standing on ground");
  const int waterStage = measureStageAfterTicks(obsWater, 93);
  require(waterStage == 1,
          "underwater penalty without Aqua Affinity slows mining by 5x (got " +
              std::to_string(waterStage) + ")");
  for (int dx = -2; dx <= 2; ++dx) {
    for (int dz = -2; dz <= 2; ++dz) {
      for (int y = 64; y <= 65; ++y) {
        const Pos wp{eyeBlock.x + dx, y, eyeBlock.z + dz};
        if (world.getBlock(wp).is(Blocks::WATER))
          world.rawSetBlock(wp, Blocks::AIR.defaultState());
      }
    }
  }
  sp->setPos(5.5, 64.0, 2.5);
  sp->deltaMovement = {};
  sp->onGround = true;
  sp->baseTick(world);
  require(!sp->isEyeInWater() && sp->onGround,
          "player back in air on ground before delayed destroy test");

  // Delayed destroy (hasDelayedDestroy_): oak log with bare hand (hardness=2.0, mod=30 => 1/60 per tick).
  // Early STOP_DESTROY_BLOCK at tick 20 (progress = 21/60 = 0.35 < 0.7) leaves block intact and
  // enters delayed destroy, completing when progress reaches 1.0 (at tick 59).
  miner.setGameMode(1);
  setCreativeSlot(miner, data, 36, ItemStack{});
  miner.setGameMode(0);
  sp->onGround = true;
  sendPlayerAction(miner, data, 0, logDelayed, 10);
  for (int i = 0; i < 20; ++i) {
    world.tick();
    miner.tick();
    watcher.tick();
  }
  sendPlayerAction(miner, data, 2, logDelayed, 11);
  require(world.getBlock(logDelayed).is(Blocks::OAK_LOG),
          "early STOP_DESTROY_BLOCK (< 0.7) does not immediately break block");
  (void)drainPackets(watcher);

  for (int i = 0; i < 38; ++i) {
    world.tick();
    miner.tick();
    watcher.tick();
    require(world.getBlock(logDelayed).is(Blocks::OAK_LOG),
            "delayed destroy waits until progress >= 1.0");
  }
  // 59th tick => ticksSpent = 59 => (59 + 1) * (1/60) = 1.0 >= 1.0
  world.tick();
  miner.tick();
  watcher.tick();
  require(world.getBlock(logDelayed).isAir(),
          "hasDelayedDestroy completes block break when progress reaches 1.0");
  require(lastStageOnPos(logDelayed) == 255,
          "hasDelayedDestroy clears crack overlay (-1 / 255) upon break");
}

// ---------------------------------------------------------------------------
// 5. Respawn anchor (charges decrement + stand-up) & worldSpawn fallback
// ---------------------------------------------------------------------------
void testRespawnAnchorAndWorldSpawnFallback(const ProtocolData &data) {
  const int gameEventId = data.packet("play", "clientbound", "game_event");

  World overworld;
  buildFloor(overworld, -1, 1, -1, 1, Blocks::STONE.defaultState());
  overworld.setWorldSpawn(Pos{14, 64, -6});

  World nether(netherDimensionType());
  buildFloor(nether, -1, 1, -1, 1, Blocks::NETHERRACK.defaultState());
  const Pos anchorPos{6, 64, 6};
  nether.setBlock(anchorPos,
                  Blocks::RESPAWN_ANCHOR.defaultState().with("charges", "2"), 3);

  DimensionStem owStem;
  owStem.id = "minecraft:overworld";
  owStem.typeId = "minecraft:overworld";
  owStem.type = overworldDimensionType();

  DimensionStem netherStem;
  netherStem.id = "minecraft:the_nether";
  netherStem.typeId = "minecraft:the_nether";
  netherStem.type = netherDimensionType();

  ServerOptions opts;
  opts.spawn = {2.5, 64.0, 2.5};
  opts.chunks = {{0, 0}};
  opts.playerId = 51001;
  opts.spawnPlayerEntity = true;
  opts.dimensionId = "minecraft:the_nether";
  opts.dimensionTypeId = "minecraft:the_nether";
  opts.availableDimensions = {"minecraft:overworld", "minecraft:the_nether"};

  Session session(nether, data, opts);
  session.setRespawnDimensionResolver(
      [&](std::string_view dim) -> std::optional<Session::RespawnDimensionTarget> {
        if (dim == "minecraft:overworld")
          return Session::RespawnDimensionTarget{&overworld, &owStem, {}};
        if (dim == "minecraft:the_nether")
          return Session::RespawnDimensionTarget{&nether, &netherStem, {}};
        return std::nullopt;
      });
  joinPlayer(session, data, "NetherRespawner");
  auto sp = session.playerEntity();
  require(sp != nullptr, "nether player entity created");
  sp->respawnPos = anchorPos;
  sp->respawnDimensionId = "minecraft:the_nether";

  DamageSource lethal = DamageSource::fromKind(DamageKind::Generic);
  lethal.bypassesArmor = true;
  lethal.bypassesInvulnerability = true;

  auto triggerDeathAndRespawn = [&]() {
    sp->invulnerableTime = 0;
    require(sp->hurtServer(session.world(), lethal, 100.0f),
            "lethal damage kills player");
    require(!sp->isAlive(), "player is dead before respawn packet");
    Writer cc;
    cc.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
    // Confirm respawn teleportation so subsequent interactions/deaths work cleanly.
    Writer tp;
    tp.varInt(2);
    session.receive(
        frame(data.packet("play", "serverbound", "accept_teleportation"),
              tp.data));
  };

  // Respawn #1: charges 2 -> 1
  (void)drainPackets(session);
  triggerDeathAndRespawn();
  require(sp->isAlive(), "player respawned at anchor #1");
  require(session.currentDimensionId() == "minecraft:the_nether",
          "player stays in Nether for charged anchor");
  require(std::abs(sp->position.x - 6.5) <= 2.0 &&
              std::abs(sp->position.z - 6.5) <= 2.0,
          "player placed at anchor stand-up position");
  require(propertyValue(nether.getBlock(anchorPos), PropertyKind::Charges, 0) == 1,
          "respawn anchor charge decremented from 2 to 1");

  // Respawn #2: charges 1 -> 0
  triggerDeathAndRespawn();
  require(propertyValue(nether.getBlock(anchorPos), PropertyKind::Charges, 0) == 0,
          "respawn anchor charge decremented from 1 to 0");

  // Respawn #3: charges == 0 -> NO_RESPAWN_BLOCK_AVAILABLE + fallback to overworld.worldSpawn
  (void)drainPackets(session);
  sp->invulnerableTime = 0;
  require(sp->hurtServer(nether, lethal, 100.0f), "player killed in nether");
  {
    Writer cc;
    cc.varInt(0);
    session.receive(
        frame(data.packet("play", "serverbound", "client_command"), cc.data));
  }
  bool sawNoRespawnBlock = false;
  for (const auto &p : drainPackets(session)) {
    if (p.id == gameEventId) {
      Reader r(p.payload);
      if (r.u8() == 0)
        sawNoRespawnBlock = true;
    }
  }
  require(sawNoRespawnBlock,
          "depleted anchor emits NO_RESPAWN_BLOCK_AVAILABLE game event");
  require(session.currentDimensionId() == "minecraft:overworld",
          "depleted anchor falls back to Overworld");
  require(std::abs(sp->position.x - 14.5) < 0.01 &&
              std::abs(sp->position.y - 64.0) < 0.01 &&
              std::abs(sp->position.z - (-5.5)) < 0.01,
          "fallback respawn uses overworld.worldSpawn instead of options_.spawn");
}

// ---------------------------------------------------------------------------
// 6. Fresh Session::finishJoin leaves hotbar empty by default
// ---------------------------------------------------------------------------
void testJoinHotbarEmptyByDefault(const ProtocolData &data) {
  World world;
  buildFloor(world, 0, 0, 0, 0, Blocks::STONE.defaultState());

  ServerOptions defaultOpts;
  defaultOpts.chunks = {{0, 0}};
  defaultOpts.playerId = 61001;
  Session vanillaSession(world, data, defaultOpts);
  joinPlayer(vanillaSession, data, "VanillaJoiner");
  for (int slot = 0; slot < 41; ++slot) {
    require(vanillaSession.inventory()[static_cast<std::size_t>(slot)].empty(),
            "default Session join must leave slot " + std::to_string(slot) +
                " empty");
  }

  ServerOptions kitOpts = defaultOpts;
  kitOpts.playerId = 61002;
  kitOpts.grantDebugRedstoneKit = true;
  Session kitSession(world, data, kitOpts);
  joinPlayer(kitSession, data, "KitJoiner");
  require(kitSession.inventory()[0].id() == "minecraft:smooth_stone" &&
              kitSession.inventory()[1].id() == "minecraft:sticky_piston" &&
              kitSession.inventory()[8].id() == "minecraft:tnt",
          "opt-in grantDebugRedstoneKit still grants debug redstone kit");
}

} // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    throw std::runtime_error("usage: batch1_gameplay_fixes_test <protocol775_dir>");
  const ProtocolData data{std::filesystem::path(argv[1])};

  testSpecialRecipesTypedComponents(data);
  testRaidOmen30SecondCountdown();
  testBlockTickingVsEntityTickingBoundary();
  testPlayerDropDelay(data);
  testFishingProgression(data);
  testThrownItemAdvancements(data);
  testMiningSpeedAndDelayedDestroy(data);
  testRespawnAnchorAndWorldSpawnFallback(data);
  testJoinHotbarEmptyByDefault(data);

  std::cout << "batch1_gameplay_fixes_test passed\n";
  return 0;
}
