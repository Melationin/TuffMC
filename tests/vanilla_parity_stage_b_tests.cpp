#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/mob/equine.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/level/spawning/mobs_at.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"
#include "tuff/world/levelgen/random_source.hpp"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

void stepTicks(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}

void buildStoneFloor(World &world, int minCx, int maxCx, int minCz, int maxCz,
                     int y = 63) {
  for (int cx = minCx; cx <= maxCx; ++cx) {
    for (int cz = minCz; cz <= maxCz; ++cz) {
      world.loadChunk(cx, cz);
      for (int x = cx * 16; x < cx * 16 + 16; ++x) {
        for (int z = cz * 16; z < cz * 16 + 16; ++z) {
          world.rawSetBlock({x, y, z}, Blocks::STONE.defaultState());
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

void placeTripWireHook(World &world, Pos hookPos, Direction clickedFace) {
  BlockPlaceContext ctx;
  ctx.clickedPos = hookPos.relative(opposite(clickedFace));
  ctx.targetPos = hookPos;
  ctx.clickedFace = clickedFace;
  ctx.horizontalFacing = clickedFace;
  const auto stateOpt = Blocks::TRIPWIRE_HOOK.getStateForPlacement(world, ctx);
  require(stateOpt.has_value(),
          "tripwire hook placement must succeed against sturdy wall");
  world.setBlock(hookPos, *stateOpt, 3);
  Blocks::TRIPWIRE_HOOK.setPlacedBy(world, hookPos, *stateOpt);
}

void placeTripWire(World &world, Pos pos) {
  BlockPlaceContext ctx;
  ctx.clickedPos = pos.relative(Direction::Down);
  ctx.targetPos = pos;
  ctx.clickedFace = Direction::Up;
  ctx.horizontalFacing = Direction::East;
  const auto stateOpt = Blocks::TRIPWIRE.getStateForPlacement(world, ctx);
  require(stateOpt.has_value(), "tripwire placement must produce state");
  world.setBlock(pos, *stateOpt, 3);
}

// ---------------------------------------------------------------------------
// 3.22 TripWireHook & TripWire lifecycle wiring
// ---------------------------------------------------------------------------
void testTripWireHookAndWireLifecycle() {
  World world;
  buildStoneFloor(world, -1, 0, -1, 0);

  // Two supporting walls for hooks facing each other along X at y=64, z=0.
  world.setBlock({-2, 64, 0}, Blocks::STONE.defaultState(), 3);
  world.setBlock({3, 64, 0}, Blocks::STONE.defaultState(), 3);

  placeTripWireHook(world, {-1, 64, 0}, Direction::East);
  placeTripWireHook(world, {2, 64, 0}, Direction::West);
  require(world.getBlock({-1, 64, 0}).get("facing") == "east",
          "west hook must face east");
  require(world.getBlock({2, 64, 0}).get("facing") == "west",
          "east hook must face west");
  require(world.getBlock({-1, 64, 0}).get("attached") == "false",
          "hook without string must start unattached");
  require(world.getBlock({2, 64, 0}).get("attached") == "false",
          "opposite hook without string must start unattached");

  // Place first wire at (0, 64, 0): still incomplete span.
  placeTripWire(world, {0, 64, 0});
  require(world.getBlock({-1, 64, 0}).get("attached") == "false",
          "partial string span must not attach hooks yet");

  // Place second wire at (1, 64, 0): complete span -> both hooks & wires attach.
  placeTripWire(world, {1, 64, 0});
  require(world.getBlock({-1, 64, 0}).get("attached") == "true",
          "west hook must attach automatically when string completes");
  require(world.getBlock({2, 64, 0}).get("attached") == "true",
          "east hook must attach automatically when string completes");
  require(world.getBlock({0, 64, 0}).get("attached") == "true",
          "wire 0 must become attached=true");
  require(world.getBlock({1, 64, 0}).get("attached") == "true",
          "wire 1 must become attached=true");
  require(world.getBlock({0, 64, 0}).get("west") == "true" &&
              world.getBlock({0, 64, 0}).get("east") == "true",
          "wire 0 must connect west to hook and east to wire 1");

  // Entity stepping into tripwire activates powered=true on wire & both hooks.
  auto zombie = std::make_shared<Zombie>("minecraft:zombie");
  zombie->setPos({0.5, 64.0, 0.5});
  zombie->oldPosition = zombie->position;
  world.addEntity(zombie);
  world.tick();
  require(world.getBlock({0, 64, 0}).get("powered") == "true",
          "entity inside tripwire must power wire");
  require(world.getBlock({-1, 64, 0}).get("powered") == "true",
          "entity inside tripwire must power west hook");
  require(world.getBlock({2, 64, 0}).get("powered") == "true",
          "entity inside tripwire must power east hook");

  // Remove entity and advance > 10 ticks: wire & hooks unpower cleanly.
  world.removeEntity(zombie);
  stepTicks(world, 12);
  require(world.getBlock({0, 64, 0}).get("powered") == "false",
          "wire must unpower after entity leaves and 10 ticks elapse");
  require(world.getBlock({-1, 64, 0}).get("powered") == "false",
          "west hook must unpower after entity leaves");
  require(world.getBlock({2, 64, 0}).get("powered") == "false",
          "east hook must unpower after entity leaves");
  require(world.getBlock({-1, 64, 0}).get("attached") == "true",
          "hooks stay attached after unpowering");

  // Breaking a wire cleanly detaches both hooks via affectNeighborsAfterRemoval.
  world.setBlock({0, 64, 0}, airState(), 3);
  stepTicks(world, 12);
  require(world.getBlock({-1, 64, 0}).get("attached") == "false",
          "breaking wire must detach west hook");
  require(world.getBlock({2, 64, 0}).get("attached") == "false",
          "breaking wire must detach east hook");
  require(world.getBlock({1, 64, 0}).get("attached") == "false",
          "remaining wire must update attached=false");

  // Reconnect and test breaking one hook detaches opposite hook & wires.
  placeTripWire(world, {0, 64, 0});
  require(world.getBlock({-1, 64, 0}).get("attached") == "true" &&
              world.getBlock({2, 64, 0}).get("attached") == "true",
          "re-placing wire must re-attach both hooks");
  world.setBlock({2, 64, 0}, airState(), 3);
  require(world.getBlock({-1, 64, 0}).get("attached") == "false",
          "breaking east hook must detach west hook");
  require(world.getBlock({1, 64, 0}).get("east") == "false",
          "breaking east hook must update adjacent wire east connection to false");

  // Reconnect and test breaking hook support wall via updateShape -> destroy -> detach opposite.
  placeTripWireHook(world, {2, 64, 0}, Direction::West);
  require(world.getBlock({-1, 64, 0}).get("attached") == "true" &&
              world.getBlock({2, 64, 0}).get("attached") == "true",
          "re-placing east hook must re-attach span");
  world.setBlock({-2, 64, 0}, airState(), 3);
  require(world.getBlock({-1, 64, 0}).isAir(),
          "breaking hook support block must break hook via updateShape");
  require(world.getBlock({2, 64, 0}).get("attached") == "false",
          "breaking support block of west hook must detach east hook");

  std::cout << "stage_b 3.22 tripwire lifecycle passed\n";
}

// ---------------------------------------------------------------------------
// 3.23 Generic World::setBlock comparator analog output notification
// ---------------------------------------------------------------------------
void testGenericSetBlockAnalogOutputNotification() {
  World world;
  buildStoneFloor(world, -1, 0, -1, 0);

  // Comparator at (0, 64, 2) reading north across solid stone at (0, 64, 1)
  // from analog source at (0, 64, 0), outputting south to wire at (0, 64, 3).
  world.setBlock({0, 64, 1}, Blocks::STONE.defaultState(), 3);
  const BlockState comp = comparatorPlacementState(Direction::South);
  world.setBlock({0, 64, 2}, comp, 3);
  diodeSetPlacedBy(world, {0, 64, 2}, comp);
  world.setBlock({0, 64, 3}, redstoneWirePlacementState(world, {0, 64, 3}), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 2}).get("powered") == "false",
          "comparator must initially be unpowered");

  // Generic setBlock placing CAKE (full = 14 analog signal) behind solid block.
  world.setBlock({0, 64, 0}, Blocks::CAKE.defaultState(), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 2}).get("powered") == "true",
          "generic setBlock(CAKE) must trigger comparator through solid block");
  require(world.getBlock({0, 64, 3}).get("power") == "14",
          "full cake must output signal 14 across solid block");

  // Generic setBlock changing CAKE bites to 3 -> signal = (7 - 3)*2 = 8.
  world.setBlock({0, 64, 0}, Blocks::CAKE.defaultState().with("bites", "3"), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 3}).get("power") == "8",
          "changing cake bites via setBlock must update comparator to 8");

  // Generic setBlock placing COMPOSTER(level=5) -> signal = 5.
  world.setBlock({0, 64, 0},
                 Blocks::COMPOSTER.defaultState().with("level", "5"), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 3}).get("power") == "5",
          "setBlock(COMPOSTER level=5) must update comparator to 5");

  // Generic setBlock placing WATER_CAULDRON(level=2) -> signal = 2.
  world.setBlock({0, 64, 0},
                 Blocks::WATER_CAULDRON.defaultState().with("level", "2"), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 3}).get("power") == "2",
          "setBlock(WATER_CAULDRON level=2) must update comparator to 2");

  // Generic setBlock placing COPPER_GOLEM_STATUE -> non-zero analog signal,
  // and removing it triggers affectNeighborsAfterRemoval -> comparator turns off.
  world.setBlock({0, 64, 0}, Blocks::COPPER_GOLEM_STATUE.defaultState(), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 3}).get("power") == "1",
          "setBlock(COPPER_GOLEM_STATUE) must update comparator to 1");

  // Removing statue via setBlock(air) clears comparator across stone via affectNeighborsAfterRemoval.
  world.setBlock({0, 64, 0}, airState(), 3);
  stepTicks(world, 4);
  require(world.getBlock({0, 64, 2}).get("powered") == "false" &&
              world.getBlock({0, 64, 3}).get("power") == "0",
          "removing copper golem statue must turn comparator off");

  std::cout << "stage_b 3.23 generic setBlock analog notification passed\n";
}

// ---------------------------------------------------------------------------
// 3.10 Snow layer thickening entity push-up
// ---------------------------------------------------------------------------
void testSnowThickeningPushesEntityUp() {
  World world;
  buildStoneFloor(world, 0, 0, 0, 0);
  setChunkBiome(world, 0, 0, "minecraft:snowy_plains");

  const Pos snowPos{4, 64, 4};
  world.setBlock(snowPos, Blocks::SNOW.defaultState().with("layers", "2"), 3);
  world.setWeatherParameters(0, 6000, true, false);
  world.setRainLevel(1.0f);
  world.rules.maxSnowAccumulationHeight = 8;

  // Layer 2 collision top is y = 64.125; Layer 3 collision top is y = 64.25.
  auto lowEntity = std::make_shared<Zombie>("minecraft:zombie");
  lowEntity->setPos({4.5, 64.125, 4.5});
  lowEntity->oldPosition = lowEntity->position;
  world.addEntity(lowEntity);

  auto highEntity = std::make_shared<Zombie>("minecraft:zombie");
  highEntity->setPos({4.5, 65.0, 4.5});
  highEntity->oldPosition = highEntity->position;
  world.addEntity(highEntity);

  world.tickPrecipitation(snowPos);
  require(world.getBlock(snowPos).get("layers") == "3",
          "snow must thicken from 2 layers to 3 layers");
  require(std::abs(lowEntity->position.y - 64.25) < 1.0e-6,
          "intersecting entity must be pushed up to new snow collision top "
          "64.25, got " +
              std::to_string(lowEntity->position.y));
  require(std::abs(highEntity->position.y - 65.0) < 1.0e-6,
          "non-intersecting entity above snow must remain at 65.0");

  std::cout << "stage_b 3.10 snow thickening push-up passed\n";
}

// ---------------------------------------------------------------------------
// 3.11 Thunderstorm lightning spawning & chunk inhabitedTime accumulation
// ---------------------------------------------------------------------------
void testThunderLightningAndInhabitedTime() {
  // (a) Open rain column lightning strike & LightningRod redirection.
  {
    World world;
    buildStoneFloor(world, 0, 1, 0, 1);
    setChunkBiome(world, 0, 0, "minecraft:plains");
    setChunkBiome(world, 1, 0, "minecraft:plains");
    setChunkBiome(world, 0, 1, "minecraft:plains");
    setChunkBiome(world, 1, 1, "minecraft:plains");
    world.setWeatherParameters(0, 6000, true, true);
    world.setRainLevel(1.0f);
    world.setThunderLevel(1.0f);

    world.tickThunderAtChunk(0, 0);
    int bolts = 0;
    for (const auto &e : world.entities) {
      if (auto *bolt = dynamic_cast<LightningBolt *>(e.get())) {
        ++bolts;
        require(!bolt->visualOnly,
                "normal thunder strike must not be visual-only");
        require(std::abs(bolt->position.y - 64.0) < 1.0e-6,
                "open-ground lightning strike must hit y=64 surface");
      }
    }
    require(bolts == 1, "tickThunderAtChunk must spawn 1 LightningBolt");

    // Place a lightning rod at (20, 64, 20): within 128 blocks of chunk (0,0).
    world.setBlock({20, 64, 20}, Blocks::LIGHTNING_ROD.defaultState(), 3);
    // Clear previous bolts.
    std::vector<std::shared_ptr<Entity>> toRemove = world.entities;
    for (const auto &e : toRemove)
      world.removeEntity(e);

    world.tickThunderAtChunk(0, 0);
    const LightningBolt *rodBolt = nullptr;
    for (const auto &e : world.entities) {
      if (auto *bolt = dynamic_cast<LightningBolt *>(e.get()))
        rodBolt = bolt;
    }
    require(rodBolt != nullptr,
            "tickThunderAtChunk with nearby lightning rod must spawn bolt");
    require(std::abs(rodBolt->position.x - 20.5) < 1.0e-6 &&
                std::abs(rodBolt->position.y - 65.0) < 1.0e-6 &&
                std::abs(rodBolt->position.z - 20.5) < 1.0e-6,
            "lightning must redirect above nearest sky-exposed lightning rod");
    require(!rodBolt->visualOnly,
            "lightning rod strike must never spawn a visual-only trap bolt");

    // (b) Skeleton trap branch under Hard local difficulty.
    world.setBlock({20, 64, 20}, airState(), 3);
    toRemove = world.entities;
    for (const auto &e : toRemove)
      world.removeEntity(e);
    world.difficulty = Difficulty::Hard;
    world.setDayTime(1512000); // max global difficulty
    world.setChunkInhabitedTime(0, 0, 3600000);
    bool foundTrap = false;
    for (int i = 0; i < 400 && !foundTrap; ++i) {
      const std::size_t beforeCount = world.entities.size();
      world.tickThunderAtChunk(0, 0);
      for (std::size_t idx = beforeCount; idx < world.entities.size(); ++idx) {
        if (auto *horse =
                dynamic_cast<SkeletonHorse *>(world.entities[idx].get())) {
          require(horse->isTrap(), "thunder trap horse must have isTrap=true");
          require(horse->getAge() == 0, "thunder trap horse must be adult");
          // Paired LightningBolt is added right after SkeletonHorse.
          require(idx + 1 < world.entities.size(),
                  "paired LightningBolt must follow SkeletonHorse");
          auto *pairedBolt =
              dynamic_cast<LightningBolt *>(world.entities[idx + 1].get());
          require(pairedBolt != nullptr && pairedBolt->visualOnly,
                  "skeleton trap lightning bolt must be visualOnly=true");
          foundTrap = true;
          break;
        }
      }
    }
    require(foundTrap,
            "Hard high-local-difficulty thunder strikes must trigger skeleton "
            "trap");
  }

  // (c) Chunk inhabitedTime accumulation during World::tick.
  {
    World world;
    buildStoneFloor(world, 0, 0, 0, 0);
    world.loadChunk(10, 10); // > 128 blocks away from player
    world.rules.spawnMobs = false;

    auto player = std::make_shared<ServerPlayer>(world, Vec3{8.0, 64.0, 8.0},
                                                 "InhabitedTester");
    world.addEntity(player);
    require(world.chunkInhabitedTime(0, 0) == 0,
            "chunk inhabitedTime must start at 0");
    stepTicks(world, 5);
    require(world.chunkInhabitedTime(0, 0) == 5,
            "player-proximate chunk inhabitedTime must increment by 5 over 5 "
            "ticks, got " +
                std::to_string(world.chunkInhabitedTime(0, 0)));
    require(world.chunkInhabitedTime(10, 10) == 0,
            "distant chunk beyond 128 blocks must not increment inhabitedTime");
  }

  std::cout << "stage_b 3.11 thunder lightning & inhabitedTime passed\n";
}

// ---------------------------------------------------------------------------
// 3.12 Local DifficultyInstance calculation
// ---------------------------------------------------------------------------
void testLocalDifficultyCalculation() {
  World world;
  buildStoneFloor(world, 0, 0, 0, 0);

  // Peaceful always returns 0.0f.
  world.difficulty = Difficulty::Peaceful;
  world.setDayTime(1512000);
  world.setChunkInhabitedTime(0, 0, 3600000);
  {
    const DifficultyInstance d = world.currentDifficultyAt({4, 64, 4});
    require(d.difficulty() == Difficulty::Peaceful,
            "base difficulty must be Peaceful");
    require(d.getEffectiveDifficulty() == 0.0f && d.getSpecialMultiplier() == 0.0f,
            "Peaceful effective difficulty and special multiplier must be 0");
  }

  // Day 0, inhabited 0 -> Normal * 0.75 = 1.5f.
  world.difficulty = Difficulty::Normal;
  world.setDayTime(0);
  world.setChunkInhabitedTime(0, 0, 0);
  {
    const DifficultyInstance d = world.currentDifficultyAt({4, 64, 4});
    require(std::abs(d.getEffectiveDifficulty() - 1.5f) < 1.0e-5f,
            "Normal at dayTime=0, inhabited=0 must be 1.5f");
    require(d.getSpecialMultiplier() == 0.0f,
            "special multiplier below 2.0 effective difficulty must be 0");
  }

  // Full global (>= 1512000) and phase 0 (1536000 = 8 * 192000 -> moon=1.0),
  // full local (3600000):
  // Normal: 2 * (0.75 + 0.25 + (0.75 + 0.25)) = 4.0f; specialMultiplier = 1.0f.
  world.setDayTime(1536000);
  world.setChunkInhabitedTime(0, 0, 3600000);
  {
    const DifficultyInstance d = world.currentDifficultyAt({4, 64, 4});
    require(std::abs(d.getEffectiveDifficulty() - 4.0f) < 1.0e-5f,
            "Normal max difficulty must equal 4.0f, got " +
                std::to_string(d.getEffectiveDifficulty()));
    require(std::abs(d.getSpecialMultiplier() - 1.0f) < 1.0e-5f,
            "special multiplier at 4.0f must equal 1.0f");
  }

  // Easy with same inputs: localScale *= 0.5 -> 1 * (0.75 + 0.25 + 0.5) = 1.5f.
  world.difficulty = Difficulty::Easy;
  {
    const DifficultyInstance d = world.currentDifficultyAt({4, 64, 4});
    require(std::abs(d.getEffectiveDifficulty() - 1.5f) < 1.0e-5f,
            "Easy max difficulty must equal 1.5f");
  }

  // Hard, New Moon (phase 4 -> dayTime = 1536000 + 4*24000, moon=0.0), half local (1800000):
  // globalScale = 0.25, localScale = 0.5 * 1.0 + 0.0 = 0.5, total = 3 * 1.5 = 4.5f.
  world.difficulty = Difficulty::Hard;
  world.setDayTime(1536000 + 4 * 24000);
  world.setChunkInhabitedTime(0, 0, 1800000);
  {
    const DifficultyInstance d = world.currentDifficultyAt({4, 64, 4});
    require(std::abs(d.getEffectiveDifficulty() - 4.5f) < 1.0e-5f,
            "Hard half-local new-moon difficulty must equal 4.5f, got " +
                std::to_string(d.getEffectiveDifficulty()));
  }

  // Unloaded chunk: localTime = 0, moonBrightness = 0 -> 3 * (0.75 + 0.25 + 0) = 3.0f.
  {
    const DifficultyInstance d = world.currentDifficultyAt({1600, 64, 1600});
    require(std::abs(d.getEffectiveDifficulty() - 3.0f) < 1.0e-5f,
            "unloaded chunk must ignore localTime & moonBrightness (3.0f), got " +
                std::to_string(d.getEffectiveDifficulty()));
  }

  std::cout << "stage_b 3.12 local DifficultyInstance passed\n";
}

// ---------------------------------------------------------------------------
// 3.21 Managed world precipitation sampling requires EntityTicking (level <= 31)
//      per ChunkMap.forEachBlockTickingChunk -> forEachEntityTickingChunk (S3A-R-P0-1)
// ---------------------------------------------------------------------------
void testManagedPrecipitationRequiresBlockTicking() {
  World world;
  buildStoneFloor(world, 0, 2, 0, 0);
  setChunkBiome(world, 0, 0, "minecraft:snowy_plains");
  setChunkBiome(world, 1, 0, "minecraft:snowy_plains");
  setChunkBiome(world, 2, 0, "minecraft:snowy_plains");

  // Simulate managed ticket levels:
  // chunk (0,0) = Full-only (level 33);
  // chunk (1,0) = BlockTicking-only (level 32, EntityTicking-false);
  // chunk (2,0) = EntityTicking (level 31).
  world.observers().blockTickPositionReady = [](Pos p) {
    const int cx = p.x >> 4;
    return (cx == 1 || cx == 2) && (p.z >> 4) == 0;
  };
  world.observers().entityTickPositionReady = [](Pos p) {
    return (p.x >> 4) == 2 && (p.z >> 4) == 0;
  };
  world.setWeatherParameters(0, 6000, true, false);
  world.setRainLevel(1.0f);
  world.rules.randomTickSpeed = 200;

  stepTicks(world, 6);

  int chunk0Snow = 0;
  int chunk1Snow = 0;
  int chunk2Snow = 0;
  for (int z = 0; z < 16; ++z) {
    for (int x = 0; x < 16; ++x) {
      if (world.getBlock({x, 64, z}).is(Blocks::SNOW))
        ++chunk0Snow;
      if (world.getBlock({16 + x, 64, z}).is(Blocks::SNOW))
        ++chunk1Snow;
      if (world.getBlock({32 + x, 64, z}).is(Blocks::SNOW))
        ++chunk2Snow;
    }
  }
  require(chunk0Snow == 0,
          "Full-only (non-BlockTicking) chunk (0,0) must never sample precipitation");
  require(chunk1Snow == 0,
          "BlockTicking-only chunk (1,0) must not sample precipitation without EntityTicking");
  require(chunk2Snow > 0,
          "EntityTicking chunk (2,0) must sample precipitation");

  std::cout << "stage_b 3.21 managed precipitation gating passed\n";
}

// ---------------------------------------------------------------------------
// 3.26 Worldgen SPAWN stage does not burn extra random.nextLong() before loop
// ---------------------------------------------------------------------------
void testWorldgenSpawnStageRngStream() {
  using namespace tuff::worldgen;

  const ChunkStep &spawnStep =
      ChunkPyramid::generationPyramid().getStepTo(ChunkStatusId::Spawn);
  ProtoChunk center(ChunkTicketPos{0, 0}, -64, 384);
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      center.setBlockState(x, 63, z, Blocks::GRASS_BLOCK.defaultState());
    }
  }
  std::vector<BaseChunk *> squareCache = {&center};
  WorldGenRegion region(spawnStep, center, squareCache, 0, 42424242LL);

  BiomeSpawnSettings settings;
  settings.creatureSpawnProbability = 0.05f;
  settings.spawners[mobCategoryIndex(MobCategory::Creature)].push_back(
      MobSpawnerData{"minecraft:sheep", 2, 4, 10});

  // Find a seed whose very first nextFloat() >= 0.05f so the while loop exits
  // after consuming ONLY that one nextFloat() if no pre-loop nextLong() was burned.
  std::int64_t seed = 1;
  while (XoroshiroRandomSource(seed).nextFloat() <
         settings.creatureSpawnProbability) {
    ++seed;
  }

  XoroshiroRandomSource rng(seed);
  const std::size_t spawned = spawnMobsForChunkGeneration(
      region, nullptr, settings, ChunkTicketPos{0, 0}, rng, /*spawnMobs=*/true);
  require(spawned == 0,
          "expected 0 spawns when initial while(nextFloat < prob) fails");

  XoroshiroRandomSource expected(seed);
  (void)expected.nextFloat(); // only the while condition draw
  require(rng.nextLong() == expected.nextLong() &&
              rng.nextFloat() == expected.nextFloat(),
          "spawnMobsForChunkGeneration must consume random.nextFloat() directly "
          "without a pre-loop random.nextLong()");

  std::cout << "stage_b 3.26 worldgen SPAWN RNG stream passed\n";
}

} // namespace

int main() {
  testTripWireHookAndWireLifecycle();
  testGenericSetBlockAnalogOutputNotification();
  testSnowThickeningPushesEntityUp();
  testThunderLightningAndInhabitedTime();
  testLocalDifficultyCalculation();
  testManagedPrecipitationRequiresBlockTicking();
  testWorldgenSpawnStageRngStream();
  return 0;
}
