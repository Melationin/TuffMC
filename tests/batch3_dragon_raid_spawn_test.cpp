#include "tuff/world/block/block.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/ender_dragon.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/spawning/custom_spawners.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/worldgen.hpp"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace tuff;
using namespace tuff::worldgen;

void require(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << '\n';
    std::exit(1);
  }
}

void prepareFlatArea(World &world, int minCx, int maxCx, int minCz, int maxCz,
                     int floorY, const Block &block,
                     std::string_view biome = "minecraft:plains") {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int sectionY = world.minY() >> 4;
           sectionY <= (world.maxY() - 1) >> 4; ++sectionY) {
        world.setSectionBiomes(cx, sectionY, cz,
                               makeUniformSectionBiomes(biome));
      }
      for (int lx = 0; lx < 16; ++lx) {
        for (int lz = 0; lz < 16; ++lz) {
          world.setBlock(Pos{cx * 16 + lx, floorY, cz * 16 + lz},
                         block.defaultState());
        }
      }
    }
  }
  world.primeHeightmaps();
}

void setChunkSkyLight(World &world, int chunkX, int chunkZ, int sky) {
  PersistedChunkLight persisted;
  persisted.isLightOn = true;
  const std::uint8_t nibble =
      static_cast<std::uint8_t>((sky << 4) | (sky & 0x0f));
  for (int sectionY = world.minY() >> 4; sectionY <= (world.maxY() - 1) >> 4;
       ++sectionY) {
    PersistedLightSection section;
    section.sectionY = sectionY;
    std::array<std::uint8_t, 2048> skyBytes{};
    skyBytes.fill(nibble);
    section.blockLight = std::array<std::uint8_t, 2048>{};
    section.skyLight = skyBytes;
    persisted.sections.push_back(std::move(section));
  }
  world.setChunkPersistedLight(chunkX, chunkZ, std::move(persisted));
}

std::shared_ptr<ServerPlayer> addPlayer(World &world, Vec3 pos) {
  auto p = std::make_shared<ServerPlayer>(world);
  p->setPos(pos.x, pos.y, pos.z);
  world.addEntity(p);
  return p;
}

int countEntitiesByType(const World &world, std::string_view id) {
  int count = 0;
  for (const auto &ent : world.entities) {
    if (ent && !ent->isRemoved() && ent->typeName() == id)
      ++count;
  }
  return count;
}

void testVillageSiegeMidnightAndBiomeSkip() {
  // (1) Eligible village in plains at midnight (dayTime == 18000): spawns zombies.
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.setDayTime(18000);
    world.setSkyDarken(11);
    prepareFlatArea(world, -3, 3, -3, 3, 63, Blocks::GRASS_BLOCK,
                    "minecraft:plains");
    // Fill dense home POIs across the village + perimeter so isVillage() holds.
    for (int x = -48; x <= 48; x += 16) {
      for (int z = -48; z <= 48; z += 16)
        world.pois().addWithTickets(PoiPos{x, 64, z}, PoiTypeId::Home, 0);
    }
    addPlayer(world, {0.5, 64.0, 0.5});

    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.rules.spawnWanderingTraders = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);

    // Roll midnight until the 1/10 chance triggers, then advance siege wave ticks.
    bool triggered = false;
    for (int attempt = 0; attempt < 150; ++attempt) {
      world.setDayTime(18000);
      world.setSkyDarken(11);
      world.customSpawners().tick(world, true);
      if (world.customSpawners().villageSiege.siegeState() ==
          VillageSiege::State::SiegeTonight) {
        triggered = true;
        break;
      }
    }
    require(triggered, "VillageSiege must eventually activate at midnight");

    world.setDayTime(18001);
    world.setSkyDarken(11);
    for (int t = 0; t < 20; ++t)
      world.customSpawners().tick(world, true);

    require(world.customSpawners().stats.villageSiegeSpawned > 0,
            "VillageSiege must record spawned zombies");
    require(countEntitiesByType(world, "minecraft:zombie") > 0,
            "VillageSiege must spawn zombies into world");
  }

  // (2) Village inside WithoutZombieSieges biome (minecraft:mushroom_fields): skipped.
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.setDayTime(18001);
    world.setSkyDarken(11);
    prepareFlatArea(world, -3, 3, -3, 3, 63, Blocks::MYCELIUM,
                    "minecraft:mushroom_fields");
    for (int x = -48; x <= 48; x += 16) {
      for (int z = -48; z <= 48; z += 16)
        world.pois().addWithTickets(PoiPos{x, 64, z}, PoiTypeId::Home, 0);
    }
    addPlayer(world, {0.5, 64.0, 0.5});
    world.customSpawners().villageSiege.setSiegeStateForTesting(
        VillageSiege::State::SiegeTonight);
    for (int t = 0; t < 25; ++t)
      world.customSpawners().tick(world, true);

    require(world.customSpawners().stats.villageSiegeBiomeRejected > 0,
            "VillageSiege must reject WithoutZombieSieges biome");
    require(countEntitiesByType(world, "minecraft:zombie") == 0,
            "VillageSiege must spawn zero zombies in mushroom_fields");
  }
  std::cout << "[batch3] VillageSiege midnight & WithoutZombieSieges ok\n";
}

void testPathfinderCheckSpawnRulesAndOcelot() {
  // (1) PathfinderMob::checkSpawnRules uses getWalkTargetValue >= 0.0f.
  {
    World world(-64, 320);
    world.enableLighting({});
    prepareFlatArea(world, 0, 0, 0, 0, 63, Blocks::STONE);
    setChunkSkyLight(world, 0, 0, 15);
    world.setSkyDarken(0);
    auto zombie = createMob("minecraft:zombie");
    require(zombie != nullptr, "zombie must exist");
    zombie->setPos(8.5, 64.0, 8.5);
    // With sky brightness 15 at noon, Monster::getWalkTargetValue == 0.5 - 1.0 < 0.
    const auto b = world.rawBrightness(Pos{8, 64, 8});
    require(b.has_value() && *b >= 8, "bright test cell must have rawBrightness >= 8");
    require(!zombie->checkSpawnRules(world, EntitySpawnReason::Natural),
            "Zombie (PathfinderMob) must fail checkSpawnRules in bright light");
    setChunkSkyLight(world, 0, 0, 0);
    require(zombie->checkSpawnRules(world, EntitySpawnReason::Natural),
            "Zombie (PathfinderMob) must pass checkSpawnRules in darkness");
    auto sheep = createMob("minecraft:sheep");
    require(sheep != nullptr, "sheep must exist");
    sheep->setPos(8.5, 64.0, 8.5);
    require(sheep->checkSpawnRules(world, EntitySpawnReason::Natural),
            "Sheep (PathfinderMob/Animal) checkSpawnRules must pass");
  }

  // (2) Ocelot::checkSpawnObstruction: y >= seaLevel and below is GRASS_BLOCK or Leaves.
  {
    World world(-64, 320);
    world.seaLevel = 63;
    prepareFlatArea(world, 0, 0, 0, 0, 62, Blocks::GRASS_BLOCK);
    auto ocelot = createMob("minecraft:ocelot");
    require(ocelot != nullptr, "ocelot must exist");

    // At seaLevel (63) on grass block -> pass.
    ocelot->setPos(8.5, 63.0, 8.5);
    require(ocelot->checkSpawnObstruction(world),
            "Ocelot must pass checkSpawnObstruction on GRASS_BLOCK at seaLevel");

    // On jungle leaves above seaLevel -> pass.
    world.setBlock(Pos{8, 65, 8}, Blocks::JUNGLE_LEAVES.defaultState());
    ocelot->setPos(8.5, 66.0, 8.5);
    require(ocelot->checkSpawnObstruction(world),
            "Ocelot must pass checkSpawnObstruction on BlockTag::Leaves");

    // Below seaLevel even on grass -> fail.
    world.setBlock(Pos{4, 61, 4}, Blocks::GRASS_BLOCK.defaultState());
    ocelot->setPos(4.5, 62.0, 4.5);
    require(!ocelot->checkSpawnObstruction(world),
            "Ocelot must fail checkSpawnObstruction below seaLevel");

    // On stone at y >= seaLevel -> fail.
    world.setBlock(Pos{6, 63, 6}, Blocks::STONE.defaultState());
    ocelot->setPos(6.5, 64.0, 6.5);
    require(!ocelot->checkSpawnObstruction(world),
            "Ocelot must fail checkSpawnObstruction on stone");

    // Inside water -> fail.
    world.setBlock(Pos{2, 64, 2}, Blocks::WATER.defaultState());
    ocelot->setPos(2.5, 64.0, 2.5);
    require(!ocelot->checkSpawnObstruction(world),
            "Ocelot must fail checkSpawnObstruction inside liquid");
  }
  std::cout << "[batch3] PathfinderMob::checkSpawnRules & Ocelot ok\n";
}

void testEndDragonFightGatewayCornersAndBe() {
  World world(0, 256);
  // Load outer gateway ring chunks around radius 96 (chunks -7..7 x -7..7).
  for (int cx = -7; cx <= 7; ++cx) {
    for (int cz = -7; cz <= 7; ++cz)
      world.loadChunk(cx, cz);
  }
  EndDragonFight fight;
  fight.init(world, 424242, Pos{0, 0, 0});
  fight.skipArenaLoadedCheck(true);

  auto dragon = fight.createNewDragon(world);
  require(dragon != nullptr, "createNewDragon must create EnderDragon");

  // Fill every block in chunks near gateway ring with END_STONE first? Better:
  // after spawn via setDragonKilled, find the placed END_GATEWAY and verify corners
  // were cleared if pre-filled or after manual spawnNewGateway. First pre-fill ring area!
  for (int x = -100; x <= 100; ++x) {
    for (int z = -100; z <= 100; ++z) {
      const int distSq = x * x + z * z;
      if (distSq >= 90 * 90 && distSq <= 102 * 102) {
        for (int y = 73; y <= 77; ++y)
          world.setBlock(Pos{x, y, z}, Blocks::END_STONE.defaultState(), 2);
      }
    }
  }

  fight.setDragonKilled(world, *dragon);

  // Locate the newly spawned END_GATEWAY around y = 75.
  std::optional<Pos> gatewayPos;
  for (int x = -102; x <= 102 && !gatewayPos.has_value(); ++x) {
    for (int z = -102; z <= 102 && !gatewayPos.has_value(); ++z) {
      const Pos candidate{x, 75, z};
      if (world.getBlock(candidate).is(Blocks::END_GATEWAY))
        gatewayPos = candidate;
    }
  }
  require(gatewayPos.has_value(), "setDragonKilled must place an END_GATEWAY");

  // Verify corner air clearing (|dx|==1 && |dz|==1 && |dy|>=1) + EndGatewayBlockEntity.
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -2; dy <= 2; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const Pos p{gatewayPos->x + dx, gatewayPos->y + dy, gatewayPos->z + dz};
        const BlockState st = world.getBlock(p);
        if (dx == 0 && dy == 0 && dz == 0) {
          require(st.is(Blocks::END_GATEWAY), "gateway center must be END_GATEWAY");
        } else if (dy == 0) {
          require(st.isAir(), "gateway dy==0 ring must be AIR");
        } else if (std::abs(dy) == 2 && dx == 0 && dz == 0) {
          require(st.is(Blocks::BEDROCK), "gateway top/bottom cap must be BEDROCK");
        } else if (std::abs(dy) == 1 && (dx == 0 || dz == 0)) {
          require(st.is(Blocks::BEDROCK), "gateway cardinal supports must be BEDROCK");
        } else {
          require(st.isAir(), "gateway corners & outer caps must be cleared to AIR");
        }
      }
    }
  }

  auto gwBe = world.getBlockEntity<EndGatewayBlockEntity>(*gatewayPos);
  require(gwBe != nullptr, "EndGatewayBlockEntity must be initialized at gatewayPos");
  require(gwBe->age == 0, "new EndGatewayBlockEntity must start with age == 0");
  require(!gwBe->exitPortal.has_value() && !gwBe->exactTeleport,
          "new dragon gateway must use delayed exit search");
  std::cout << "[batch3] EndDragonFight gateway corner AIR & BE init ok\n";
}

void testRaidEntityTickingAndHorn() {
  World world(-64, 320);
  world.setDifficulty(Difficulty::Normal);
  prepareFlatArea(world, -6, 6, -6, 6, 63, Blocks::GRASS_BLOCK,
                  "minecraft:plains");
  world.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);

  auto player = addPlayer(world, {0.5, 64.0, 0.5});

  std::vector<SoundBroadcast> sounds;
  world.observers().soundObserver = [&](const SoundBroadcast &b) {
    sounds.push_back(b);
  };

  bool entityTickReady = false;
  world.observers().entityTickPositionReady = [&](Pos) {
    return entityTickReady;
  };

  Raid *raid = world.raids().createOrExtendRaid(world, *player, Pos{0, 64, 0});
  require(raid != nullptr, "Raid must be created at village POI");
  require(raid->absorbRaidOmen(*player) || true, "raid setup");
  // Set raid Omen level so wave can start.
  raid->setRaidOmenLevel(1);

  // While entityTickPositionReady returns false, raid cannot spawn waves or play horn.
  for (int t = 0; t < 310; ++t) {
    if (raid->isStopped())
      break;
    raid->tick(world);
    if (!sounds.empty())
      break;
  }
  require(sounds.empty(),
          "Raid must not spawn/play horn while entityTickPositionReady is false");

  // Re-create a fresh ongoing raid once entityTickPositionReady becomes true.
  World world2(-64, 320);
  world2.setDifficulty(Difficulty::Normal);
  prepareFlatArea(world2, -6, 6, -6, 6, 63, Blocks::GRASS_BLOCK,
                  "minecraft:plains");
  world2.pois().addWithTickets(PoiPos{0, 64, 0}, PoiTypeId::Home, 0);
  auto player2 = addPlayer(world2, {0.5, 64.0, 0.5});

  std::vector<SoundBroadcast> sounds2;
  world2.observers().soundObserver = [&](const SoundBroadcast &b) {
    sounds2.push_back(b);
  };
  world2.observers().entityTickPositionReady = [](Pos) { return true; };

  Raid *raid2 = world2.raids().createOrExtendRaid(world2, *player2, Pos{0, 64, 0});
  require(raid2 != nullptr, "Raid2 must be created");
  raid2->setRaidOmenLevel(1);
  for (int t = 0; t < 320; ++t)
    raid2->tick(world2);

  bool sawHorn = false;
  for (const SoundBroadcast &s : sounds2) {
    if (s.soundId == "minecraft:event.raid.horn" &&
        s.source == SoundSource::Neutral && s.volume == 64.0f) {
      sawHorn = true;
      break;
    }
  }
  require(sawHorn,
          "Raid wave start must emit minecraft:event.raid.horn (sounds=" +
              std::to_string(sounds2.size()) +
              " groupsSpawned=" + std::to_string(raid2->groupsSpawned()) +
              " stopped=" + std::to_string(raid2->isStopped() ? 1 : 0) +
              " players=" + std::to_string(world2.players().size()) + ")");
  std::cout << "[batch3] Raid entityTickPositionReady & RAID_HORN ok\n";
}

void testWanderingTraderPersistenceAndLlamaLeash(
    const std::filesystem::path &scratchDir) {
  // (1) WanderingTraderSpawner SavedData round-trip.
  {
    const std::filesystem::path datPath =
        WanderingTraderSpawner::savedDataPath(scratchDir);
    std::error_code ec;
    std::filesystem::remove_all(scratchDir, ec);

    WanderingTraderSpawner writer;
    writer.setSpawnDelayForTesting(14400);
    writer.setSpawnChanceForTesting(75);
    require(writer.dirty(), "modifying delay/chance must mark SavedData dirty");
    require(writer.saveIfDirty(datPath), "saveIfDirty must write file");
    require(!writer.dirty(), "saveIfDirty must clear dirty flag");
    require(std::filesystem::exists(datPath),
            "wandering_trader.dat must exist on disk");

    WanderingTraderSpawner reader;
    require(reader.loadFile(datPath), "loadFile must succeed");
    require(reader.spawnDelay() == 14400,
            "loaded spawnDelay must match 14400");
    require(reader.spawnChance() == 75,
            "loaded spawnChance must match 75");
  }

  // (2) Spawned trader llamas record trader's UUID as leash holder & survive NBT round-trip.
  {
    World world(-64, 320);
    prepareFlatArea(world, -5, 5, -5, 5, 63, Blocks::GRASS_BLOCK,
                    "minecraft:plains");
    addPlayer(world, {0.5, 64.0, 0.5});
    world.rules.spawnPatrols = false;
    world.rules.spawnPhantoms = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);

    bool spawned = false;
    for (int attempt = 0; attempt < 200; ++attempt) {
      world.customSpawners().wanderingTrader.setTickDelayForTesting(1);
      world.customSpawners().wanderingTrader.setSpawnDelayForTesting(1200);
      world.customSpawners().wanderingTrader.setSpawnChanceForTesting(100);
      world.customSpawners().tick(world, true);
      if (world.customSpawners().stats.traderLlamasSpawned > 0) {
        spawned = true;
        break;
      }
    }
    require(spawned, "WanderingTraderSpawner must spawn trader + llamas");

    std::shared_ptr<Mob> trader;
    std::vector<std::shared_ptr<Mob>> llamas;
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved())
        continue;
      if (ent->typeName() == "minecraft:wandering_trader")
        trader = std::dynamic_pointer_cast<Mob>(ent);
      else if (ent->typeName() == "minecraft:trader_llama")
        llamas.push_back(std::dynamic_pointer_cast<Mob>(ent));
    }
    require(trader != nullptr, "wandering_trader must exist");
    require(!llamas.empty(), "at least one trader_llama must be spawned");

    for (const auto &llama : llamas) {
      require(llama->isLeashed(), "trader llama must be leashed");
      require(llama->leashHolderUuid().has_value() &&
                  *llama->leashHolderUuid() == trader->uuid,
              "trader llama leashHolderUuid must match trader UUID");

      std::string err;
      const nbt::Tag encoded = entity_codec::encodeEntityNbt(*llama, err);
      require(encoded.isCompound(), "encodeEntityNbt must succeed: " + err);
      auto decoded = entity_codec::decodeEntityNbt(world, encoded);
      require(decoded.entity != nullptr, "decodeEntityNbt must succeed");
      auto restoredLlama = std::dynamic_pointer_cast<Mob>(decoded.entity);
      require(restoredLlama != nullptr, "restored llama must be Mob");
      require(restoredLlama->isLeashed(), "restored llama must stay leashed");
      require(restoredLlama->leashHolderUuid().has_value() &&
                  *restoredLlama->leashHolderUuid() == trader->uuid,
              "restored llama leashHolderUuid must persist across NBT round-trip");
    }
  }
  std::cout << "[batch3] WanderingTrader SavedData & llama leash UUID ok\n";
}

void testPatrolCoordsAndBiomeGuard() {
  // (1) Patrol spawns at integer coords (no +0.5).
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.setDayTime(125000); // Overworld day 5+ gate (PatrolSpawner.java)
    world.setSkyDarken(0);
    prepareFlatArea(world, -5, 5, -5, 5, 63, Blocks::GRASS_BLOCK,
                    "minecraft:plains");
    addPlayer(world, {0.5, 64.0, 0.5});
    world.rules.spawnWanderingTraders = false;
    world.rules.spawnPhantoms = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);

    bool spawned = false;
    for (int attempt = 0; attempt < 200; ++attempt) {
      world.customSpawners().patrol.setNextTickForTesting(0);
      world.customSpawners().tick(world, true);
      if (world.customSpawners().stats.patrolPillagers > 0) {
        spawned = true;
        break;
      }
    }
    require(spawned, "PatrolSpawner must spawn pillagers in plains");
    for (const auto &ent : world.entities) {
      if (ent && ent->typeName() == "minecraft:pillager") {
        require(std::floor(ent->position.x) == ent->position.x &&
                    std::floor(ent->position.z) == ent->position.z,
                "Patrol pillager must spawn at block integer x/z (not +0.5)");
      }
    }
  }

  // (2) mushroom_fields blocks patrol spawn.
  {
    World world(-64, 320);
    world.setDifficulty(Difficulty::Normal);
    world.setDayTime(125000); // Overworld day 5+ gate (PatrolSpawner.java)
    world.setSkyDarken(0);
    prepareFlatArea(world, -5, 5, -5, 5, 63, Blocks::MYCELIUM,
                    "minecraft:mushroom_fields");
    addPlayer(world, {0.5, 64.0, 0.5});
    world.rules.spawnWanderingTraders = false;
    world.rules.spawnPhantoms = false;
    world.customSpawners().cat.setNextTickForTesting(1000000);

    for (int attempt = 0; attempt < 80; ++attempt) {
      world.customSpawners().patrol.setNextTickForTesting(0);
      world.customSpawners().tick(world, true);
    }
    require(world.customSpawners().stats.patrolBiomeRejected > 0,
            "PatrolSpawner must reject mushroom_fields biome");
    require(countEntitiesByType(world, "minecraft:pillager") == 0,
            "PatrolSpawner must spawn zero pillagers in mushroom_fields");
  }
  std::cout << "[batch3] PatrolSpawner integer coords & biome guard ok\n";
}

void testServerPlayerTimeSinceRestPersistence() {
  World world(-64, 320);
  auto player = std::make_shared<ServerPlayer>(world);
  player->setPos(0.5, 64.0, 0.5);
  player->timeSinceRest = 98765;

  nbt::Tag compound = nbt::Tag::makeCompound();
  player->addAdditionalSaveData(compound);
  const nbt::Tag *tag = compound.get("TimeSinceRest");
  require(tag != nullptr && tag->isInteger() && tag->asNumber() == 98765,
          "ServerPlayer::addAdditionalSaveData must write TimeSinceRest");

  auto restored = std::make_shared<ServerPlayer>(world);
  restored->timeSinceRest = 0;
  restored->readAdditionalSaveData(compound);
  require(restored->timeSinceRest == 98765,
          "ServerPlayer::readAdditionalSaveData must restore TimeSinceRest");
  std::cout << "[batch3] ServerPlayer timeSinceRest persistence ok\n";
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path scratch =
      std::filesystem::temp_directory_path() / "tuff-b3-dragon-raid-spawn-scratch";
  if (argc >= 3)
    scratch = std::filesystem::path(argv[2]);

  testVillageSiegeMidnightAndBiomeSkip();
  testPathfinderCheckSpawnRulesAndOcelot();
  testEndDragonFightGatewayCornersAndBe();
  testRaidEntityTickingAndHorn();
  testWanderingTraderPersistenceAndLlamaLeash(scratch);
  testPatrolCoordsAndBiomeGuard();
  testServerPlayerTimeSinceRestPersistence();

  std::cout << "All batch3_dragon_raid_spawn_test checks passed.\n";
  return 0;
}
