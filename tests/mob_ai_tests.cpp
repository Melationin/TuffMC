#include "redstone/core/shapes.hpp"
#include "redstone/world/block/block.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/level/engine.hpp"
#include "redstone/world/level/world_diagnostics.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

namespace {
using namespace redstone;

void require(bool cond, const char *expr, int line) {
  if (!cond) {
    std::fprintf(stderr, "mob_ai_tests failed at line %d: %s\n", line, expr);
    std::abort();
  }
}

#define MOB_AI_CHECK(cond) require((cond), #cond, __LINE__)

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

std::shared_ptr<ServerPlayer> spawnSurvivalPlayer(World &world, Vec3 pos,
                                                  const char *name = "Steve") {
  auto player = std::make_shared<ServerPlayer>(world, pos, name);
  player->creative = false;
  player->spectator = false;
  player->onGround = true;
  world.addEntity(player);
  return player;
}

void testNoAiMobDoesNotTickAi() {
  World world;
  world.setSeed(12345);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

  auto player = spawnSurvivalPlayer(world, {3.5, 64.0, 0.5});
  auto zombie = createMob(world, "minecraft:zombie");
  MOB_AI_CHECK(zombie != nullptr);
  zombie->setPos({0.5, 64.0, 0.5});
  zombie->onGround = true;
  zombie->setNoAi(true);
  zombie->setPersistenceRequired();
  world.addEntity(zombie);

  const Vec3 startPos = zombie->position;
  for (int i = 0; i < 40; ++i) {
    world.tick();
  }

  MOB_AI_CHECK(zombie->noActionTime == 0);
  MOB_AI_CHECK(zombie->getTarget() == nullptr);
  MOB_AI_CHECK(!zombie->isAggressive());
  MOB_AI_CHECK(zombie->navigation().isDone());
  MOB_AI_CHECK(std::abs(zombie->position.x - startPos.x) < 1.0e-6);
  MOB_AI_CHECK(std::abs(zombie->position.y - startPos.y) < 1.0e-6);
  MOB_AI_CHECK(std::abs(zombie->position.z - startPos.z) < 1.0e-6);
  MOB_AI_CHECK(std::abs(player->health() - player->maxHealth()) < 1.0e-6f);
}

void testZombieIgnoresCreativeSpectatorAndChasesSurvivalAroundWall() {
  World world;
  world.setSeed(42);
  world.setDifficulty(Difficulty::Normal);
  fillFloor(world, Blocks::STONE.defaultState(), -12, 16, 63, -12, 12);

  // Creative & spectator players nearby should be ignored.
  auto creativePlayer = std::make_shared<ServerPlayer>(
      world, Vec3{-2.5, 64.0, 0.5}, "Creative");
  creativePlayer->creative = true;
  creativePlayer->spectator = false;
  world.addEntity(creativePlayer);

  auto spectatorPlayer = std::make_shared<ServerPlayer>(
      world, Vec3{-2.5, 64.0, 1.5}, "Spectator");
  spectatorPlayer->creative = false;
  spectatorPlayer->spectator = true;
  world.addEntity(spectatorPlayer);

  auto zombie = createMob(world, "minecraft:zombie");
  MOB_AI_CHECK(zombie != nullptr);
  zombie->setPos({0.5, 64.0, 0.5});
  zombie->onGround = true;
  zombie->setPersistenceRequired();
  world.addEntity(zombie);

  for (int i = 0; i < 30; ++i) {
    world.tick();
  }
  MOB_AI_CHECK(zombie->getTarget() == nullptr);
  MOB_AI_CHECK(!zombie->isAggressive());

  // Place a 2-block-tall wall at x=4, z=-1..2, y=64..65 (open at z=-2).
  // Player is initially visible through z=-2, then moves behind the wall so
  // GroundPathNavigation must detour around z=-2.
  for (int z = -1; z <= 2; ++z) {
    world.setBlock(Pos{4, 64, z}, Blocks::STONE.defaultState(), 18);
    world.setBlock(Pos{4, 65, z}, Blocks::STONE.defaultState(), 18);
  }
  auto survivalPlayer = spawnSurvivalPlayer(world, {6.5, 64.0, -2.5}, "Victim");
  for (int i = 0; i < 40 && zombie->getTarget() == nullptr; ++i) {
    world.tick();
  }
  MOB_AI_CHECK(zombie->getTarget() == survivalPlayer);

  survivalPlayer->setPos({6.5, 64.0, 0.5});
  world.synchronizeEntityAfterMove(*survivalPlayer, {6.5, 64.0, -2.5});

  bool sawAggressiveFlag = false;
  bool damagedPlayer = false;
  for (int i = 0; i < 200; ++i) {
    world.tick();
    const std::int8_t flags =
        zombie->entityData().get<std::int8_t>(Mob::kDataMobFlagsId);
    if ((flags & Mob::kMobFlagAggressive) != 0) {
      sawAggressiveFlag = true;
    }
    if (survivalPlayer->health() < survivalPlayer->maxHealth()) {
      damagedPlayer = true;
      break;
    }
  }
  MOB_AI_CHECK(sawAggressiveFlag);
  MOB_AI_CHECK(damagedPlayer);
  MOB_AI_CHECK(zombie->position.x > 4.5);
}

void testCreeperSwellExplodeAndDeflate() {
  // Part A: Creeper approaches survival player, swells, explodes after maxSwell,
  // damages player & terrain, and discards itself.
  {
    World world;
    world.setSeed(77);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::DIRT.defaultState(), -10, 10, 63, -10, 10);

    auto player = spawnSurvivalPlayer(world, {3.5, 64.0, 0.5});
    auto creeperEntity = createMob(world, "minecraft:creeper");
    auto *creeper = dynamic_cast<Creeper *>(creeperEntity.get());
    MOB_AI_CHECK(creeper != nullptr);
    creeper->setPos({0.5, 64.0, 0.5});
    creeper->onGround = true;
    creeper->setPersistenceRequired();
    world.addEntity(creeperEntity);

    bool sawSwelling = false;
    bool exploded = false;
    for (int i = 0; i < 160; ++i) {
      world.tick();
      if (creeper->getSwellDir() > 0 && creeper->swell() > 0) {
        sawSwelling = true;
      }
      if (creeper->isRemoved()) {
        exploded = true;
        break;
      }
    }
    MOB_AI_CHECK(sawSwelling);
    MOB_AI_CHECK(exploded);
    MOB_AI_CHECK(world.diagnostics().explosionStats.explosions >= 1);
    MOB_AI_CHECK(world.diagnostics().explosionStats.destroyed >= 1);
    MOB_AI_CHECK(player->health() < player->maxHealth());
  }

  // Part B: Creeper deflates when player moves out of 7-block range before 30 ticks.
  {
    World world;
    world.setSeed(88);
    world.setDifficulty(Difficulty::Normal);
    fillFloor(world, Blocks::STONE.defaultState(), -12, 20, 63, -12, 12);

    auto player = spawnSurvivalPlayer(world, {2.5, 64.0, 0.5});
    auto creeperEntity = createMob(world, "minecraft:creeper");
    auto *creeper = dynamic_cast<Creeper *>(creeperEntity.get());
    MOB_AI_CHECK(creeper != nullptr);
    creeper->setPos({0.5, 64.0, 0.5});
    creeper->onGround = true;
    creeper->setPersistenceRequired();
    world.addEntity(creeperEntity);

    // Wait until Creeper starts swelling (target acquired & within 3 blocks).
    for (int i = 0; i < 40 && creeper->swell() < 5; ++i) {
      world.tick();
    }
    MOB_AI_CHECK(creeper->swell() >= 5);
    MOB_AI_CHECK(!creeper->isRemoved());

    // Move player beyond 7 blocks (e.g. 12 blocks away) so SwellGoal sets swellDir = -1.
    player->setPos({12.5, 64.0, 0.5});
    world.synchronizeEntityAfterMove(*player, {2.5, 64.0, 0.5});

    for (int i = 0; i < 20; ++i) {
      world.tick();
    }
    MOB_AI_CHECK(!creeper->isRemoved());
    MOB_AI_CHECK(creeper->getSwellDir() == -1);
    MOB_AI_CHECK(creeper->swell() == 0);
  }
}

void testAnimalPanicAndRandomStroll() {
  // Part A: Cow flees via PanicGoal when hurt by an attacker.
  {
    World world;
    world.setSeed(99);
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -16, 16, 63, -16, 16);

    auto cow = createMob(world, "minecraft:cow");
    auto attacker = createMob(world, "minecraft:zombie");
    MOB_AI_CHECK(cow != nullptr && attacker != nullptr);
    cow->setPos({0.5, 64.0, 0.5});
    cow->onGround = true;
    cow->setPersistenceRequired();
    attacker->setPos({-3.5, 64.0, 0.5});
    attacker->onGround = true;
    attacker->setNoAi(true);
    attacker->setPersistenceRequired();
    world.addEntity(cow);
    world.addEntity(attacker);

    const Vec3 startPos = cow->position;
    cow->hurtServer(world, DamageSource::fromKind(DamageKind::Attack, attacker.get()),
                    1.0f);
    MOB_AI_CHECK(cow->lastHurtByMob() != nullptr);

    bool moved = false;
    for (int i = 0; i < 40; ++i) {
      world.tick();
      if ((cow->position - startPos).lengthSqr() > 0.25) {
        moved = true;
        break;
      }
    }
    MOB_AI_CHECK(moved);
  }

  // Part B: Idle cow strolls via WaterAvoidingRandomStrollGoal.
  {
    World world;
    world.setSeed(101);
    for (int y = 56; y <= 62; ++y) {
      fillFloor(world, Blocks::DIRT.defaultState(), -16, 16, y, -16, 16);
    }
    fillFloor(world, Blocks::GRASS_BLOCK.defaultState(), -16, 16, 63, -16, 16);

    auto cow = createMob(world, "minecraft:cow");
    MOB_AI_CHECK(cow != nullptr);
    cow->setPos({0.5, 64.0, 0.5});
    cow->onGround = true;
    cow->setPersistenceRequired();
    world.addEntity(cow);

    const Vec3 startPos = cow->position;
    bool strolled = false;
    for (int i = 0; i < 600; ++i) {
      // Keep noActionTime below 100 like when a player is within 32 blocks.
      cow->noActionTime = 0;
      world.tick();
      if ((cow->position - startPos).lengthSqr() > 0.5) {
        strolled = true;
        break;
      }
    }
    MOB_AI_CHECK(strolled);
  }
}

void testMobFarmOpenTrapdoorEndToEnd() {
  World world;
  world.setSeed(2026);
  world.setDifficulty(Difficulty::Normal);
  loadArea(world, -4, 12, -4, 4);

  // Pit floor at y=50, start platform x=-2..2 y=63, target platform x=5..8 y=63.
  // Gap at x=3..4 has OPEN trapdoors at y=63, z=-1..1 over the 13-block pit!
  fillFloor(world, Blocks::STONE.defaultState(), -4, 10, 50, -4, 4);
  fillFloor(world, Blocks::STONE.defaultState(), -2, 2, 63, -2, 2);
  fillFloor(world, Blocks::STONE.defaultState(), 5, 8, 63, -2, 2);
  const BlockState openTrapdoor =
      Blocks::OAK_TRAPDOOR.defaultState().with("open", "true");
  for (int z = -1; z <= 1; ++z) {
    world.setBlock(Pos{3, 63, z}, openTrapdoor, 18);
    world.setBlock(Pos{4, 63, z}, openTrapdoor, 18);
  }

  auto player = spawnSurvivalPlayer(world, {6.5, 64.0, 0.5});
  (void)player;
  auto zombie = createMob(world, "minecraft:zombie");
  MOB_AI_CHECK(zombie != nullptr);
  zombie->setPos({0.5, 64.0, 0.5});
  zombie->onGround = true;
  zombie->setPersistenceRequired();
  world.addEntity(zombie);

  bool fellIntoPit = false;
  for (int i = 0; i < 160; ++i) {
    world.tick();
    if (zombie->position.y < 60.0) {
      fellIntoPit = true;
      break;
    }
  }
  MOB_AI_CHECK(fellIntoPit);
}

void testSlimeHopAttackAndSplit() {
  World world;
  world.setSeed(303);
  world.setDifficulty(Difficulty::Normal);
  fillFloor(world, Blocks::STONE.defaultState(), -12, 12, 63, -12, 12);

  auto player = spawnSurvivalPlayer(world, {1.2, 64.0, 0.5});
  auto slimeEntity = createMob(world, "minecraft:slime");
  auto *slime = dynamic_cast<Slime *>(slimeEntity.get());
  MOB_AI_CHECK(slime != nullptr);
  slime->setSize(4, true);
  slime->setPos({0.5, 64.0, 0.5});
  slime->onGround = true;
  slime->setPersistenceRequired();
  world.addEntity(slimeEntity);

  bool sawHop = false;
  bool dealtTouchDamage = false;
  for (int i = 0; i < 80; ++i) {
    world.tick();
    if (slime->position.y > 64.05 && !slime->onGround) {
      sawHop = true;
    }
    if (player->health() < player->maxHealth()) {
      dealtTouchDamage = true;
    }
    if (sawHop && dealtTouchDamage) {
      break;
    }
  }
  MOB_AI_CHECK(sawHop);
  MOB_AI_CHECK(dealtTouchDamage);

  // Kill the size-4 slime and verify it splits into 2..4 size-2 slimes after death animation.
  MOB_AI_CHECK(slime->hurtServer(
      world, DamageSource::fromKind(DamageKind::GenericKill), 1000.0f));
  MOB_AI_CHECK(slime->isDeadOrDying());

  for (int i = 0; i < 25; ++i) {
    world.tick();
  }
  MOB_AI_CHECK(slime->isRemoved());

  int childCount = 0;
  for (const auto &e : world.entities) {
    if (!e || e->isRemoved())
      continue;
    if (auto *child = dynamic_cast<Slime *>(e.get())) {
      MOB_AI_CHECK(child->getSize() == 2);
      ++childCount;
    }
  }
  MOB_AI_CHECK(childCount >= 2 && childCount <= 4);
}

void testFloatGoalInDeepWater() {
  World world;
  world.setSeed(404);
  loadArea(world, -4, 4, -4, 4);
  fillFloor(world, Blocks::STONE.defaultState(), -4, 4, 59, -4, 4);
  for (int y = 60; y <= 65; ++y) {
    for (int x = -3; x <= 3; ++x) {
      for (int z = -3; z <= 3; ++z) {
        world.setBlock(Pos{x, y, z}, Blocks::WATER.defaultState(), 18);
      }
    }
  }

  auto cow = createMob(world, "minecraft:cow");
  MOB_AI_CHECK(cow != nullptr);
  cow->setPos({0.5, 61.0, 0.5});
  cow->setPersistenceRequired();
  world.addEntity(cow);

  double maxY = cow->position.y;
  for (int i = 0; i < 60; ++i) {
    world.tick();
    if (cow->position.y > maxY) {
      maxY = cow->position.y;
    }
  }
  MOB_AI_CHECK(maxY > 63.0);
}

void testHurtByTargetGoalRetaliation() {
  World world;
  world.setSeed(505);
  world.setDifficulty(Difficulty::Normal);
  fillFloor(world, Blocks::STONE.defaultState(), -8, 8, 63, -8, 8);

  auto defender = createMob(world, "minecraft:zombie");
  auto aggressor = createMob(world, "minecraft:skeleton");
  MOB_AI_CHECK(defender != nullptr && aggressor != nullptr);
  defender->setPos({0.5, 64.0, 0.5});
  defender->onGround = true;
  defender->setPersistenceRequired();
  aggressor->setPos({1.5, 64.0, 0.5});
  aggressor->onGround = true;
  aggressor->setNoAi(true);
  aggressor->setPersistenceRequired();
  world.addEntity(defender);
  world.addEntity(aggressor);

  const float startHp = aggressor->health();
  defender->hurtServer(
      world, DamageSource::fromKind(DamageKind::MobAttack, aggressor.get()),
      2.0f);

  bool retaliated = false;
  for (int i = 0; i < 40; ++i) {
    world.tick();
    if (aggressor->health() < startHp) {
      retaliated = true;
      break;
    }
  }
  MOB_AI_CHECK(defender->getTarget() == aggressor);
  MOB_AI_CHECK(retaliated);
}

} // namespace

int main() {
  testNoAiMobDoesNotTickAi();
  testZombieIgnoresCreativeSpectatorAndChasesSurvivalAroundWall();
  testCreeperSwellExplodeAndDeflate();
  testAnimalPanicAndRandomStroll();
  testMobFarmOpenTrapdoorEndToEnd();
  testSlimeHopAttackAndSplit();
  testFloatGoalInDeepWater();
  testHurtByTargetGoalRetaliation();
  std::cout << "All mob_ai_tests passed!\n";
  return 0;
}
