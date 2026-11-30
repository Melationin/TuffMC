#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/aquatic_mobs.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/nether_mobs.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

namespace {
using namespace tuff;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "level_effects_tests failed at line %d: %s\n", line,
                 expr);
    std::abort();
  }
}

#define LE_CHECK(cond) require((cond), #cond, __LINE__)

void loadArea(World &world, int minX, int maxX, int minZ, int maxZ) {
  for (int cx = (minX >> 4) - 1; cx <= (maxX >> 4) + 1; ++cx) {
    for (int cz = (minZ >> 4) - 1; cz <= (maxZ >> 4) + 1; ++cz) {
      world.loadChunk(cx, cz);
    }
  }
}

void fillFloor(World &world, const BlockState &state, int minX, int maxX, int y,
               int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, y, z}, state, 18);
    }
  }
}

void buildWaterPool(World &world, int minX, int maxX, int minY, int maxY,
                    int minZ, int maxZ) {
  loadArea(world, minX, maxX, minZ, maxZ);
  for (int x = minX; x <= maxX; ++x) {
    for (int z = minZ; z <= maxZ; ++z) {
      world.setBlock(Pos{x, minY - 1, z}, Blocks::STONE.defaultState(), 18);
      for (int y = minY; y <= maxY; ++y) {
        world.setBlock(Pos{x, y, z}, Blocks::WATER.defaultState(), 18);
      }
    }
  }
}

std::shared_ptr<ServerPlayer> spawnPlayer(World &world, Vec3 pos,
                                          bool creative = false,
                                          const char *name = "Tester") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = creative;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

std::string trimLine(std::string s) {
  while (!s.empty() &&
         (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' ||
          s.back() == '\t')) {
    s.pop_back();
  }
  return s;
}

std::unordered_set<std::string> loadTsvIds(const std::filesystem::path &path) {
  std::ifstream in(path);
  LE_CHECK(in.is_open());
  std::unordered_set<std::string> ids;
  std::string line;
  while (std::getline(in, line)) {
    line = trimLine(std::move(line));
    if (line.empty()) {
      continue;
    }
    const std::size_t firstTab = line.find('\t');
    LE_CHECK(firstTab != std::string::npos);
    const std::size_t secondTab = line.find('\t', firstTab + 1);
    std::string id = secondTab == std::string::npos
                         ? line.substr(firstTab + 1)
                         : line.substr(firstTab + 1, secondTab - firstTab - 1);
    id = trimLine(std::move(id));
    if (!id.empty()) {
      ids.insert(std::move(id));
    }
  }
  LE_CHECK(!ids.empty());
  return ids;
}

void testNullObserverAndEmptyIdSafety() {
  World world;
  world.setSeed(7701);
  const std::uint64_t expectedNext = [&]() {
    World ref;
    ref.setSeed(7701);
    return static_cast<std::uint64_t>(ref.random.nextLong());
  }();

  // Default World has empty WorldObservers — all broadcast calls must be no-op safe.
  world.levelEvent(LevelEvents::SOUND_BLAZE_FIREBALL, Pos{1, 64, 2}, 0);
  world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK,
                             Pos{1, 64, 2}, Blocks::GRASS_BLOCK.defaultState());
  world.globalLevelEvent(LevelEvents::SOUND_DRAGON_DEATH, Pos{0, 64, 0}, 0);
  world.playSound("minecraft:entity.squid.squirt", SoundSource::Neutral,
                  Pos{1, 64, 2}, 0.4f, 1.0f);
  world.playSound("minecraft:entity.squid.squirt", SoundSource::Neutral,
                  Vec3{1.5, 64.5, 2.5}, 0.4f, 1.0f, std::nullopt, 32.0f);

  auto dummy = createMob(world, "minecraft:squid");
  LE_CHECK(dummy != nullptr);
  dummy->setPos({3.25, 64.5, -4.75});
  world.addEntity(dummy);
  world.playEntitySound("minecraft:entity.squid.squirt", SoundSource::Neutral,
                        *dummy, 0.4f, 1.0f);
  world.sendParticles("minecraft:squid_ink", Vec3{1.0, 65.0, 2.0}, 4,
                      Vec3{0.1, 0.2, 0.3}, 0.05f);

  // Also test empty sound/particle IDs with active observers -> ignored safely.
  int calls = 0;
  world.observers().soundObserver = [&](const SoundBroadcast &) { ++calls; };
  world.observers().soundEntityObserver = [&](const EntitySoundBroadcast &) {
    ++calls;
  };
  world.observers().particleObserver = [&](const ParticleBroadcast &) {
    ++calls;
  };
  world.playSound("", SoundSource::Neutral, Vec3{0.0, 64.0, 0.0});
  world.playEntitySound("", SoundSource::Neutral, *dummy);
  world.sendParticles("", Vec3{0.0, 64.0, 0.0}, 1, Vec3{}, 0.0f);
  LE_CHECK(calls == 0);

  // World::random must remain completely unperturbed.
  LE_CHECK(static_cast<std::uint64_t>(world.random.nextLong()) == expectedNext);
}

void testWorldBroadcastApis(
    const std::unordered_set<std::string> &validSounds,
    const std::unordered_set<std::string> &validParticles) {
  World world;
  world.setSeed(7702);

  World refWorld;
  refWorld.setSeed(7702);

  std::vector<LevelEventBroadcast> levelEvents;
  std::vector<SoundBroadcast> sounds;
  std::vector<EntitySoundBroadcast> entitySounds;
  std::vector<ParticleBroadcast> particles;

  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };
  world.observers().soundEntityObserver = [&](const EntitySoundBroadcast &ev) {
    entitySounds.push_back(ev);
  };
  world.observers().particleObserver = [&](const ParticleBroadcast &ev) {
    particles.push_back(ev);
  };

  // 1. levelEvent (local)
  world.levelEvent(LevelEvents::SOUND_DISPENSER_DISPENSE, Pos{10, 70, -5}, 42,
                   99);
  LE_CHECK(levelEvents.size() == 1);
  LE_CHECK(levelEvents[0].type == LevelEvents::SOUND_DISPENSER_DISPENSE);
  LE_CHECK(levelEvents[0].pos == (Pos{10, 70, -5}));
  LE_CHECK(levelEvents[0].data == 42);
  LE_CHECK(!levelEvents[0].globalEvent);
  LE_CHECK(levelEvents[0].excludeEntityId == std::optional<int>{99});
  LE_CHECK(!levelEvents[0].blockStateData.has_value());

  // 2. levelEventBlockState (preserves blockStateData)
  const BlockState grassState = Blocks::GRASS_BLOCK.defaultState();
  world.levelEventBlockState(LevelEvents::PARTICLES_DESTROY_BLOCK,
                             Pos{3, 64, -7}, grassState, 17);
  LE_CHECK(levelEvents.size() == 2);
  LE_CHECK(levelEvents[1].type == LevelEvents::PARTICLES_DESTROY_BLOCK);
  LE_CHECK(levelEvents[1].pos == (Pos{3, 64, -7}));
  LE_CHECK(!levelEvents[1].globalEvent);
  LE_CHECK(levelEvents[1].excludeEntityId == std::optional<int>{17});
  LE_CHECK(levelEvents[1].blockStateData.has_value());
  LE_CHECK(*levelEvents[1].blockStateData == grassState);

  // 3. globalLevelEvent respecting rules.globalSoundEvents
  LE_CHECK(WorldGameRules{}.globalSoundEvents == true);
  world.rules.globalSoundEvents = true;
  world.globalLevelEvent(LevelEvents::SOUND_END_PORTAL_SPAWN, Pos{0, 64, 0}, 7);
  LE_CHECK(levelEvents.size() == 3);
  LE_CHECK(levelEvents[2].type == LevelEvents::SOUND_END_PORTAL_SPAWN);
  LE_CHECK(levelEvents[2].pos == (Pos{0, 64, 0}));
  LE_CHECK(levelEvents[2].data == 7);
  LE_CHECK(levelEvents[2].globalEvent);

  world.rules.globalSoundEvents = false;
  world.globalLevelEvent(LevelEvents::SOUND_WITHER_BOSS_SPAWN, Pos{4, 65, 8},
                         11);
  LE_CHECK(levelEvents.size() == 4);
  LE_CHECK(levelEvents[3].type == LevelEvents::SOUND_WITHER_BOSS_SPAWN);
  LE_CHECK(levelEvents[3].pos == (Pos{4, 65, 8}));
  LE_CHECK(levelEvents[3].data == 11);
  LE_CHECK(!levelEvents[3].globalEvent);

  // 4. playSound (Pos & Vec3 overloads) + deterministic seed without perturbing World::random
  world.playSound("block.stone.break", SoundSource::Blocks, Pos{5, 66, -3},
                  0.8f, 1.15f, 12);
  world.playSound("minecraft:entity.blaze.shoot", SoundSource::Hostile,
                  Vec3{12.25, 68.5, -9.75}, 1.2f, 0.9f, 34, 48.0f);
  LE_CHECK(sounds.size() == 2);
  LE_CHECK(sounds[0].soundId == "minecraft:block.stone.break");
  LE_CHECK(validSounds.contains(sounds[0].soundId));
  LE_CHECK(sounds[0].source == SoundSource::Blocks);
  LE_CHECK(std::abs(sounds[0].pos.x - 5.5) < 1.0e-9);
  LE_CHECK(std::abs(sounds[0].pos.y - 66.5) < 1.0e-9);
  LE_CHECK(std::abs(sounds[0].pos.z - (-2.5)) < 1.0e-9);
  LE_CHECK(std::abs(sounds[0].volume - 0.8f) < 1.0e-6f);
  LE_CHECK(std::abs(sounds[0].pitch - 1.15f) < 1.0e-6f);
  LE_CHECK(sounds[0].excludeEntityId == std::optional<int>{12});
  LE_CHECK(!sounds[0].fixedRange.has_value());

  LE_CHECK(sounds[1].soundId == "minecraft:entity.blaze.shoot");
  LE_CHECK(validSounds.contains(sounds[1].soundId));
  LE_CHECK(sounds[1].source == SoundSource::Hostile);
  LE_CHECK(std::abs(sounds[1].pos.x - 12.25) < 1.0e-9);
  LE_CHECK(std::abs(sounds[1].pos.y - 68.5) < 1.0e-9);
  LE_CHECK(std::abs(sounds[1].pos.z - (-9.75)) < 1.0e-9);
  LE_CHECK(std::abs(sounds[1].volume - 1.2f) < 1.0e-6f);
  LE_CHECK(std::abs(sounds[1].pitch - 0.9f) < 1.0e-6f);
  LE_CHECK(sounds[1].excludeEntityId == std::optional<int>{34});
  LE_CHECK(sounds[1].fixedRange.has_value() &&
           std::abs(*sounds[1].fixedRange - 48.0f) < 1.0e-6f);

  // 5. playEntitySound
  auto squid = createMob(world, "minecraft:squid");
  LE_CHECK(squid != nullptr);
  squid->setPos({-2.5, 62.75, 8.125});
  world.addEntity(squid);
  world.playEntitySound("entity.squid.squirt", SoundSource::Neutral, *squid,
                        0.4f, 1.05f, 55, 24.0f);
  LE_CHECK(entitySounds.size() == 1);
  LE_CHECK(entitySounds[0].soundId == "minecraft:entity.squid.squirt");
  LE_CHECK(validSounds.contains(entitySounds[0].soundId));
  LE_CHECK(entitySounds[0].source == SoundSource::Neutral);
  LE_CHECK(entitySounds[0].entityId == squid->id);
  LE_CHECK(std::abs(entitySounds[0].entityPos.x - (-2.5)) < 1.0e-9);
  LE_CHECK(std::abs(entitySounds[0].entityPos.y - 62.75) < 1.0e-9);
  LE_CHECK(std::abs(entitySounds[0].entityPos.z - 8.125) < 1.0e-9);
  LE_CHECK(std::abs(entitySounds[0].volume - 0.4f) < 1.0e-6f);
  LE_CHECK(std::abs(entitySounds[0].pitch - 1.05f) < 1.0e-6f);
  LE_CHECK(entitySounds[0].excludeEntityId == std::optional<int>{55});
  LE_CHECK(entitySounds[0].fixedRange.has_value() &&
           std::abs(*entitySounds[0].fixedRange - 24.0f) < 1.0e-6f);

  // Verify deterministic soundSeedGenerator_ matches fresh World and does NOT touch World::random.
  {
    World clone;
    clone.setSeed(7702);
    std::vector<std::int64_t> cloneSeeds;
    clone.observers().soundObserver = [&](const SoundBroadcast &ev) {
      cloneSeeds.push_back(ev.seed);
    };
    clone.observers().soundEntityObserver =
        [&](const EntitySoundBroadcast &ev) { cloneSeeds.push_back(ev.seed); };
    clone.playSound("block.stone.break", SoundSource::Blocks, Pos{5, 66, -3});
    clone.playSound("minecraft:entity.blaze.shoot", SoundSource::Hostile,
                    Vec3{0.0, 0.0, 0.0});
    clone.playEntitySound("entity.squid.squirt", SoundSource::Neutral, *squid);
    LE_CHECK(cloneSeeds.size() == 3);
    LE_CHECK(cloneSeeds[0] == sounds[0].seed);
    LE_CHECK(cloneSeeds[1] == sounds[1].seed);
    LE_CHECK(cloneSeeds[2] == entitySounds[0].seed);
    LE_CHECK(sounds[0].seed != sounds[1].seed);
  }
  LE_CHECK(world.random.nextLong() == refWorld.random.nextLong());
  LE_CHECK(world.random.nextDouble() == refWorld.random.nextDouble());

  // 6. sendParticles covering all 12 ParticlePayload variants + flags
  world.sendParticles("flame", Vec3{1.0, 64.0, 2.0}, 5, Vec3{0.1, 0.2, 0.3},
                      0.05f, SimpleParticlePayload{}, true, true, 101);
  world.sendParticles("minecraft:block", Vec3{2.0, 64.0, 3.0}, 10,
                      Vec3{0.4, 0.5, 0.6}, 0.2f,
                      BlockParticlePayload{Blocks::STONE.defaultState()},
                      false, true, std::nullopt);
  const ItemStack apple = itemStack("minecraft:apple", 1);
  world.sendParticles("minecraft:item", Vec3{3.0, 64.0, 4.0}, 8,
                      Vec3{0.2, 0.2, 0.2}, 0.1f, ItemParticlePayload{apple},
                      true, false, 202);
  world.sendParticles("minecraft:entity_effect", Vec3{4.0, 64.0, 5.0}, 1,
                      Vec3{0.0, 0.0, 0.0}, 0.0f,
                      ColorParticlePayload{static_cast<std::int32_t>(0x80FF3366)},
                      false, false, std::nullopt);
  world.sendParticles("minecraft:dust", Vec3{5.0, 64.0, 6.0}, 3,
                      Vec3{0.1, 0.1, 0.1}, 0.0f,
                      DustParticlePayload{0x00AA55, 1.5f}, false, false,
                      std::nullopt);
  world.sendParticles(
      "minecraft:dust_color_transition", Vec3{6.0, 64.0, 7.0}, 2,
      Vec3{0.1, 0.1, 0.1}, 0.0f,
      DustColorTransitionPayload{0xFF0000, 0x0000FF, 2.0f}, true, true, 303);
  world.sendParticles("minecraft:dragon_breath", Vec3{7.0, 64.0, 8.0}, 6,
                      Vec3{0.3, 0.3, 0.3}, 0.05f, PowerParticlePayload{1.25f},
                      false, false, std::nullopt);
  world.sendParticles("minecraft:effect", Vec3{8.0, 64.0, 9.0}, 4,
                      Vec3{0.2, 0.2, 0.2}, 0.1f,
                      SpellParticlePayload{0x33CCFF, 0.75f}, false, false,
                      std::nullopt);
  world.sendParticles("minecraft:sculk_charge", Vec3{9.0, 64.0, 10.0}, 1,
                      Vec3{}, 0.0f, SculkChargeParticlePayload{0.5f}, false,
                      false, std::nullopt);
  world.sendParticles("minecraft:shriek", Vec3{10.0, 64.0, 11.0}, 1, Vec3{},
                      0.0f, ShriekParticlePayload{12}, false, true,
                      std::nullopt);
  world.sendParticles("minecraft:vibration", Vec3{11.0, 64.0, 12.0}, 1, Vec3{},
                      0.0f,
                      VibrationParticlePayload{false, Pos{15, 65, 16}, 0, 0.0f,
                                               18},
                      true, false, std::nullopt);
  world.sendParticles(
      "minecraft:vibration", Vec3{12.0, 64.0, 13.0}, 1, Vec3{}, 0.0f,
      VibrationParticlePayload{true, Pos{}, squid->id, 0.45f, 9}, false, true,
      404);
  world.sendParticles("minecraft:trail", Vec3{13.0, 64.0, 14.0}, 1, Vec3{},
                      0.0f,
                      TrailParticlePayload{Vec3{20.0, 70.0, 21.0}, 0x55FF55, 20},
                      true, true, std::nullopt);

  LE_CHECK(particles.size() == 13);
  for (const auto &p : particles) {
    LE_CHECK(validParticles.contains(p.particleId));
  }

  LE_CHECK(particles[0].particleId == "minecraft:flame");
  LE_CHECK(std::holds_alternative<SimpleParticlePayload>(particles[0].payload));
  LE_CHECK(particles[0].count == 5);
  LE_CHECK(particles[0].overrideLimiter && particles[0].alwaysShow);
  LE_CHECK(particles[0].targetEntityId == std::optional<int>{101});

  LE_CHECK(std::holds_alternative<BlockParticlePayload>(particles[1].payload));
  LE_CHECK(std::get<BlockParticlePayload>(particles[1].payload).state ==
           Blocks::STONE.defaultState());
  LE_CHECK(!particles[1].overrideLimiter && particles[1].alwaysShow);

  LE_CHECK(std::holds_alternative<ItemParticlePayload>(particles[2].payload));
  LE_CHECK(std::get<ItemParticlePayload>(particles[2].payload).item.id() ==
           "minecraft:apple");
  LE_CHECK(particles[2].targetEntityId == std::optional<int>{202});

  LE_CHECK(std::holds_alternative<ColorParticlePayload>(particles[3].payload));
  LE_CHECK(std::get<ColorParticlePayload>(particles[3].payload).argb ==
           static_cast<std::int32_t>(0x80FF3366));

  LE_CHECK(std::holds_alternative<DustParticlePayload>(particles[4].payload));
  LE_CHECK(std::get<DustParticlePayload>(particles[4].payload).rgb == 0x00AA55);
  LE_CHECK(std::abs(std::get<DustParticlePayload>(particles[4].payload).scale -
                    1.5f) < 1.0e-6f);

  LE_CHECK(std::holds_alternative<DustColorTransitionPayload>(
      particles[5].payload));
  {
    const auto &dct =
        std::get<DustColorTransitionPayload>(particles[5].payload);
    LE_CHECK(dct.fromRgb == 0xFF0000 && dct.toRgb == 0x0000FF &&
             std::abs(dct.scale - 2.0f) < 1.0e-6f);
    LE_CHECK(particles[5].targetEntityId == std::optional<int>{303});
  }

  LE_CHECK(std::holds_alternative<PowerParticlePayload>(particles[6].payload));
  LE_CHECK(std::abs(std::get<PowerParticlePayload>(particles[6].payload).power -
                    1.25f) < 1.0e-6f);

  LE_CHECK(std::holds_alternative<SpellParticlePayload>(particles[7].payload));
  {
    const auto &sp = std::get<SpellParticlePayload>(particles[7].payload);
    LE_CHECK(sp.rgb == 0x33CCFF && std::abs(sp.power - 0.75f) < 1.0e-6f);
  }

  LE_CHECK(
      std::holds_alternative<SculkChargeParticlePayload>(particles[8].payload));
  LE_CHECK(
      std::abs(
          std::get<SculkChargeParticlePayload>(particles[8].payload).roll -
          0.5f) < 1.0e-6f);

  LE_CHECK(std::holds_alternative<ShriekParticlePayload>(particles[9].payload));
  LE_CHECK(std::get<ShriekParticlePayload>(particles[9].payload).delay == 12);

  LE_CHECK(
      std::holds_alternative<VibrationParticlePayload>(particles[10].payload));
  {
    const auto &vib =
        std::get<VibrationParticlePayload>(particles[10].payload);
    LE_CHECK(!vib.isEntity && vib.blockPos == (Pos{15, 65, 16}) &&
             vib.arrivalInTicks == 18);
  }

  LE_CHECK(
      std::holds_alternative<VibrationParticlePayload>(particles[11].payload));
  {
    const auto &vib =
        std::get<VibrationParticlePayload>(particles[11].payload);
    LE_CHECK(vib.isEntity && vib.entityId == squid->id &&
             std::abs(vib.yOffset - 0.45f) < 1.0e-6f &&
             vib.arrivalInTicks == 9);
    LE_CHECK(particles[11].targetEntityId == std::optional<int>{404});
  }

  LE_CHECK(std::holds_alternative<TrailParticlePayload>(particles[12].payload));
  {
    const auto &tr = std::get<TrailParticlePayload>(particles[12].payload);
    LE_CHECK(std::abs(tr.target.x - 20.0) < 1.0e-9 &&
             std::abs(tr.target.y - 70.0) < 1.0e-9 &&
             std::abs(tr.target.z - 21.0) < 1.0e-9);
    LE_CHECK(tr.rgb == 0x55FF55 && tr.duration == 20);
  }
}

void testBlazeAndGhastLevelEvents() {
  // Blaze fireball emits LevelEvents::SOUND_BLAZE_FIREBALL (1018).
  {
    World world;
    world.setSeed(7801);
    fillFloor(world, Blocks::NETHER_BRICKS.defaultState(), -16, 16, 63, -16, 16);

    std::vector<LevelEventBroadcast> events;
    world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      events.push_back(ev);
    };

    auto blaze = createMob(world, "minecraft:blaze");
    LE_CHECK(blaze != nullptr);
    blaze->setPos({0.5, 64.0, 0.5});
    blaze->onGround = true;
    world.addEntity(blaze);

    auto player = spawnPlayer(world, {10.5, 64.0, 0.5});
    player->uuid = {1, 2, 3, 4};

    for (int t = 0; t < 110; ++t) {
      world.tick();
    }

    int blazeShootCount = 0;
    for (const auto &ev : events) {
      if (ev.type == LevelEvents::SOUND_BLAZE_FIREBALL) {
        LE_CHECK(ev.data == 0);
        LE_CHECK(!ev.globalEvent);
        ++blazeShootCount;
      }
    }
    LE_CHECK(blazeShootCount >= 3);

    // Silent blaze suppresses SOUND_BLAZE_FIREBALL.
    events.clear();
    blaze->setSilent(true);
    for (int t = 0; t < 130; ++t) {
      world.tick();
    }
    for (const auto &ev : events) {
      LE_CHECK(ev.type != LevelEvents::SOUND_BLAZE_FIREBALL);
    }
  }

  // Ghast warn & shoot emit SOUND_GHAST_WARNING (1015) and SOUND_GHAST_FIREBALL (1016).
  {
    World world;
    world.setSeed(7802);
    fillFloor(world, Blocks::NETHERRACK.defaultState(), -32, 32, 63, -32, 32);

    std::vector<LevelEventBroadcast> events;
    world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
      events.push_back(ev);
    };

    auto ghast = createMob(world, "minecraft:ghast");
    LE_CHECK(ghast != nullptr);
    ghast->setPos({0.5, 72.0, 0.5});
    world.addEntity(ghast);

    auto player = spawnPlayer(world, {20.5, 72.0, 0.5});
    player->uuid = {5, 6, 7, 8};

    int warnIndex = -1;
    int shootIndex = -1;
    for (int t = 0; t < 60 && shootIndex < 0; ++t) {
      world.tick();
      for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].type == LevelEvents::SOUND_GHAST_WARNING &&
            warnIndex < 0) {
          warnIndex = static_cast<int>(i);
          LE_CHECK(events[i].data == 0 && !events[i].globalEvent);
        }
        if (events[i].type == LevelEvents::SOUND_GHAST_FIREBALL &&
            shootIndex < 0) {
          shootIndex = static_cast<int>(i);
          LE_CHECK(events[i].data == 0 && !events[i].globalEvent);
        }
      }
    }
    LE_CHECK(warnIndex >= 0);
    LE_CHECK(shootIndex > warnIndex);

    // Silent ghast suppresses both 1015 and 1016.
    events.clear();
    ghast->setSilent(true);
    for (int t = 0; t < 80; ++t) {
      world.tick();
    }
    for (const auto &ev : events) {
      LE_CHECK(ev.type != LevelEvents::SOUND_GHAST_WARNING);
      LE_CHECK(ev.type != LevelEvents::SOUND_GHAST_FIREBALL);
    }
  }
}

void testSquidAndGlowSquidInkEmitters(
    const std::unordered_set<std::string> &validSounds,
    const std::unordered_set<std::string> &validParticles) {
  World world;
  world.setSeed(7901);
  buildWaterPool(world, -12, 12, 59, 67, -12, 12);

  World refWorld;
  refWorld.setSeed(7901);
  buildWaterPool(refWorld, -12, 12, 59, 67, -12, 12);

  std::vector<SoundBroadcast> sounds;
  std::vector<ParticleBroadcast> particles;
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };
  world.observers().particleObserver = [&](const ParticleBroadcast &ev) {
    particles.push_back(ev);
  };

  auto squid = createMob(world, "minecraft:squid");
  auto glow = createMob(world, "minecraft:glow_squid");
  LE_CHECK(squid != nullptr && glow != nullptr);
  squid->setPos({0.5, 63.0, 0.5});
  glow->setPos({-4.5, 63.0, -4.5});
  world.addEntity(squid);
  world.addEntity(glow);

  auto attacker = spawnPlayer(world, {3.5, 63.0, 0.5});

  // Reference world spawns the same entities so world.random parity check holds.
  {
    auto refSquid = createMob(refWorld, "minecraft:squid");
    auto refGlow = createMob(refWorld, "minecraft:glow_squid");
    refSquid->setPos({0.5, 63.0, 0.5});
    refGlow->setPos({-4.5, 63.0, -4.5});
    refWorld.addEntity(refSquid);
    refWorld.addEntity(refGlow);
    (void)spawnPlayer(refWorld, {3.5, 63.0, 0.5});
  }

  // Squid hurt -> entity.squid.squirt + 30 squid_ink particles.
  LE_CHECK(squid->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                             attacker.get()),
      1.0f));
  LE_CHECK(sounds.size() == 1);
  LE_CHECK(sounds[0].soundId == "minecraft:entity.squid.squirt");
  LE_CHECK(validSounds.contains(sounds[0].soundId));
  LE_CHECK(sounds[0].source == SoundSource::Neutral);
  LE_CHECK(std::abs(sounds[0].volume - 0.4f) < 1.0e-6f);
  LE_CHECK(sounds[0].pitch >= 0.8f && sounds[0].pitch <= 1.2f);
  LE_CHECK(particles.size() == 30);
  for (const auto &p : particles) {
    LE_CHECK(p.particleId == "minecraft:squid_ink");
    LE_CHECK(validParticles.contains(p.particleId));
    LE_CHECK(p.count == 0);
    LE_CHECK(std::abs(p.maxSpeed - 0.1f) < 1.0e-6f);
    LE_CHECK(std::holds_alternative<SimpleParticlePayload>(p.payload));
  }

  // GlowSquid hurt -> entity.glow_squid.squirt + 30 glow_squid_ink particles.
  sounds.clear();
  particles.clear();
  LE_CHECK(glow->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                             attacker.get()),
      1.0f));
  LE_CHECK(sounds.size() == 1);
  LE_CHECK(sounds[0].soundId == "minecraft:entity.glow_squid.squirt");
  LE_CHECK(validSounds.contains(sounds[0].soundId));
  LE_CHECK(sounds[0].source == SoundSource::Neutral);
  LE_CHECK(std::abs(sounds[0].volume - 0.4f) < 1.0e-6f);
  LE_CHECK(particles.size() == 30);
  for (const auto &p : particles) {
    LE_CHECK(p.particleId == "minecraft:glow_squid_ink");
    LE_CHECK(validParticles.contains(p.particleId));
    LE_CHECK(p.count == 0);
    LE_CHECK(std::abs(p.maxSpeed - 0.1f) < 1.0e-6f);
  }

  // Silent squid suppresses squirt sound while still emitting ink particles.
  sounds.clear();
  particles.clear();
  squid->hurtTime = 0;
  squid->invulnerableTime = 0;
  squid->setSilent(true);
  LE_CHECK(squid->hurtServer(
      world,
      DamageSource::fromKind(DamageKind::PlayerAttack, attacker.get(),
                             attacker.get()),
      1.0f));
  LE_CHECK(sounds.empty());
  LE_CHECK(particles.size() == 30);

  // spawnInk must not perturb World::random.
  LE_CHECK(world.random.nextLong() == refWorld.random.nextLong());
}

void testEatBlockGoalLevelEventAndMobGriefing() {
  LE_CHECK(WorldGameRules{}.mobGriefing == true);

  World world;
  world.setSeed(8001);
  fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -8, 8, 63, -8, 8);
  world.setBlock(Pos{0, 64, 0}, Blocks::SHORT_GRASS.defaultState(), 18);
  world.setBlock(Pos{4, 64, 4}, Blocks::SHORT_GRASS.defaultState(), 18);

  std::vector<LevelEventBroadcast> levelEvents;
  std::vector<std::pair<GameEventId, Vec3>> gameEvents;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &) {
    gameEvents.emplace_back(id, pos);
  };

  auto sheep =
      std::dynamic_pointer_cast<Sheep>(createMob(world, "minecraft:sheep"));
  LE_CHECK(sheep != nullptr);
  sheep->setPos({0.5, 64.0, 0.5});
  sheep->onGround = true;
  sheep->setBaby(true);
  world.addEntity(sheep);

  EatBlockGoal eatGoal(*sheep);
  auto driveEat = [&]() {
    bool started = false;
    for (int attempt = 0; attempt < 500 && !started; ++attempt) {
      if (eatGoal.canUse(world)) {
        eatGoal.start(world);
        started = true;
      }
    }
    LE_CHECK(started);
    while (eatGoal.canContinueToUse(world)) {
      eatGoal.tick(world);
    }
  };

  // 1. Eating SHORT_GRASS with mobGriefing=true emits 2001 (SHORT_GRASS) + BlockDestroy.
  sheep->setSheared(true);
  driveEat();
  LE_CHECK(world.getBlock(Pos{0, 64, 0}).isAir());
  LE_CHECK(!sheep->isSheared());
  LE_CHECK(levelEvents.size() == 1);
  LE_CHECK(levelEvents[0].type == LevelEvents::PARTICLES_DESTROY_BLOCK);
  LE_CHECK(levelEvents[0].pos == (Pos{0, 64, 0}));
  LE_CHECK(levelEvents[0].blockStateData.has_value() &&
           *levelEvents[0].blockStateData == Blocks::SHORT_GRASS.defaultState());
  bool sawBlockDestroy = false;
  for (const auto &[gid, gpos] : gameEvents) {
    if (gid == GameEventId::BlockDestroy &&
        std::abs(gpos.x - 0.5) < 1.0e-6 &&
        std::abs(gpos.y - 64.5) < 1.0e-6 &&
        std::abs(gpos.z - 0.5) < 1.0e-6) {
      sawBlockDestroy = true;
    }
  }
  LE_CHECK(sawBlockDestroy);

  // 2. Eating GRASS_BLOCK below with mobGriefing=true emits 2001 (GRASS_BLOCK) and sets DIRT.
  levelEvents.clear();
  gameEvents.clear();
  sheep->setPos({2.5, 64.0, 2.5});
  sheep->setSheared(true);
  driveEat();
  LE_CHECK(world.getBlock(Pos{2, 63, 2}).is(Blocks::DIRT));
  LE_CHECK(!sheep->isSheared());
  LE_CHECK(levelEvents.size() == 1);
  LE_CHECK(levelEvents[0].type == LevelEvents::PARTICLES_DESTROY_BLOCK);
  LE_CHECK(levelEvents[0].pos == (Pos{2, 63, 2}));
  LE_CHECK(levelEvents[0].blockStateData.has_value() &&
           *levelEvents[0].blockStateData == Blocks::GRASS_BLOCK.defaultState());

  // 3. With mobGriefing=false, neither SHORT_GRASS nor GRASS_BLOCK is broken/converted or emits 2001,
  //    while mob_.ate(world) still regrows wool.
  world.rules.mobGriefing = false;
  levelEvents.clear();
  gameEvents.clear();
  sheep->setPos({4.5, 64.0, 4.5});
  sheep->setSheared(true);
  driveEat();
  LE_CHECK(world.getBlock(Pos{4, 64, 4}).is(Blocks::SHORT_GRASS));
  LE_CHECK(!sheep->isSheared());
  LE_CHECK(levelEvents.empty());

  sheep->setPos({6.5, 64.0, 6.5});
  sheep->setSheared(true);
  driveEat();
  LE_CHECK(world.getBlock(Pos{6, 63, 6}).is(Blocks::GRASS_BLOCK));
  LE_CHECK(!sheep->isSheared());
  LE_CHECK(levelEvents.empty());
}

void testBlockFluidAndVibrationEmitters(
    const std::unordered_set<std::string> &validSounds,
    const std::unordered_set<std::string> &validParticles) {
  World world;
  world.setSeed(7742);
  loadArea(world, -8, 16, -8, 16);

  std::vector<LevelEventBroadcast> levelEvents;
  std::vector<SoundBroadcast> sounds;
  std::vector<ParticleBroadcast> particles;
  world.observers().levelEventObserver = [&](const LevelEventBroadcast &ev) {
    levelEvents.push_back(ev);
  };
  world.observers().soundObserver = [&](const SoundBroadcast &ev) {
    sounds.push_back(ev);
  };
  world.observers().particleObserver = [&](const ParticleBroadcast &ev) {
    particles.push_back(ev);
  };

  // 1. Lava + water reaction emits LevelEvents::LAVA_FIZZ (1501).
  fillFloor(world, Blocks::STONE.defaultState(), -2, 6, 63, -2, 6);
  world.setBlock(Pos{0, 64, 0}, Blocks::LAVA.defaultState(), 3);
  world.setBlock(Pos{1, 64, 0}, Blocks::WATER.defaultState(), 3);
  bool sawFizz = false;
  for (const auto &ev : levelEvents) {
    if (ev.type == LevelEvents::LAVA_FIZZ && ev.pos == (Pos{0, 64, 0})) {
      sawFizz = true;
    }
  }
  LE_CHECK(sawFizz);

  // 2. Lever use emits minecraft:block.lever.click.
  sounds.clear();
  const Pos leverPos{3, 64, 0};
  world.setBlock(leverPos,
                 Blocks::LEVER.defaultState()
                     .with("face", "floor")
                     .with("facing", "north")
                     .with("powered", "false"),
                 3);
  const BlockUseContext useCtx{};
  LE_CHECK(Blocks::LEVER.useWithoutItem(world, leverPos,
                                        world.getBlock(leverPos), useCtx));
  bool sawLeverSound = false;
  for (const auto &s : sounds) {
    if (s.soundId == "minecraft:block.lever.click" &&
        s.source == SoundSource::Blocks) {
      LE_CHECK(validSounds.contains(s.soundId));
      sawLeverSound = true;
    }
  }
  LE_CHECK(sawLeverSound);

  // 3. NoteBlock use + blockEvent emits minecraft:note particle + Records instrument sound.
  sounds.clear();
  particles.clear();
  const Pos notePos{5, 64, 0};
  world.setBlock(notePos, Blocks::NOTE_BLOCK.defaultState().with("note", "11"), 3);
  LE_CHECK(Blocks::NOTE_BLOCK.useWithoutItem(world, notePos,
                                             world.getBlock(notePos), useCtx));
  world.tick();
  bool sawNoteParticle = false;
  bool sawNoteSound = false;
  for (const auto &p : particles) {
    if (p.particleId == "minecraft:note" && p.count == 0) {
      LE_CHECK(validParticles.contains(p.particleId));
      sawNoteParticle = true;
    }
  }
  for (const auto &s : sounds) {
    if (s.source == SoundSource::Records && s.volume == 3.0f) {
      LE_CHECK(validSounds.contains(s.soundId));
      sawNoteSound = true;
    }
  }
  LE_CHECK(sawNoteParticle);
  LE_CHECK(sawNoteSound);

  // 4. SculkSensor + VibrationSystem emits minecraft:vibration particle with VibrationParticlePayload.
  particles.clear();
  const Pos sensorPos{10, 64, 0};
  world.setBlock(sensorPos, Blocks::SCULK_SENSOR.defaultState(), 3);
  world.gameEvent(GameEventId::BlockPlace, Vec3{12.5, 64.5, 0.5},
                  GameEventContext{});
  world.tick();
  bool sawVibrationParticle = false;
  for (const auto &p : particles) {
    if (p.particleId == "minecraft:vibration" &&
        std::holds_alternative<VibrationParticlePayload>(p.payload)) {
      LE_CHECK(validParticles.contains(p.particleId));
      const auto &vp = std::get<VibrationParticlePayload>(p.payload);
      LE_CHECK(!vp.isEntity);
      LE_CHECK(vp.blockPos == sensorPos);
      LE_CHECK(vp.arrivalInTicks > 0);
      sawVibrationParticle = true;
    }
  }
  LE_CHECK(sawVibrationParticle);
}

} // namespace

int main(int argc, char **argv) {
  std::filesystem::path protocolDir;
  if (argc >= 2) {
    protocolDir = argv[1];
  } else if (std::filesystem::exists("assets/protocol775/sound_events.tsv")) {
    protocolDir = "assets/protocol775";
  } else {
    protocolDir = "../assets/protocol775";
  }

  const auto validSounds = loadTsvIds(protocolDir / "sound_events.tsv");
  const auto validParticles = loadTsvIds(protocolDir / "particle_types.tsv");

  testNullObserverAndEmptyIdSafety();
  testWorldBroadcastApis(validSounds, validParticles);
  testBlazeAndGhastLevelEvents();
  testSquidAndGlowSquidInkEmitters(validSounds, validParticles);
  testEatBlockGoalLevelEventAndMobGriefing();
  testBlockFluidAndVibrationEmitters(validSounds, validParticles);

  std::cout << "level_effects_tests passed\n";
  return 0;
}
