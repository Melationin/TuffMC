#include "redstone/world/entity/player_spatial_grid.hpp"

#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/level/engine.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace redstone;

void require(bool cond, const char *msg) {
  if (!cond) {
    throw std::runtime_error(msg);
  }
}

void testCellCoordinates() {
  require(PlayerSpatialGrid::cellCoord(-65.0) == -2, "-65 -> -2");
  require(PlayerSpatialGrid::cellCoord(-64.5) == -2, "-64.5 -> -2");
  require(PlayerSpatialGrid::cellCoord(-64.0) == -1, "-64 -> -1");
  require(PlayerSpatialGrid::cellCoord(-63.999) == -1, "-63.999 -> -1");
  require(PlayerSpatialGrid::cellCoord(-1.0) == -1, "-1 -> -1");
  require(PlayerSpatialGrid::cellCoord(-0.001) == -1, "-0.001 -> -1");
  require(PlayerSpatialGrid::cellCoord(0.0) == 0, "0 -> 0");
  require(PlayerSpatialGrid::cellCoord(63.999) == 0, "63.999 -> 0");
  require(PlayerSpatialGrid::cellCoord(64.0) == 1, "64 -> 1");
  require(PlayerSpatialGrid::packCellKey(-1, -1) !=
              PlayerSpatialGrid::packCellKey(-1, 0),
          "distinct packed cell keys");
}

void testCrudAndSwapRemove() {
  World world(-64, 320);
  auto p1 = std::make_shared<ServerPlayer>(world, Vec3{10.0, 64.0, 10.0}, "p1");
  auto p2 = std::make_shared<ServerPlayer>(world, Vec3{20.0, 64.0, 20.0}, "p2");
  auto p3 = std::make_shared<ServerPlayer>(world, Vec3{150.0, 64.0, -70.0}, "p3");
  p1->id = 1;
  p2->id = 2;
  p3->id = 3;

  PlayerSpatialGrid grid;
  grid.add(*p1);
  grid.add(*p2);
  grid.add(*p3);
  require(grid.size() == 3, "size after 3 adds");
  require(grid.nonSpectatorCount() == 3, "all 3 non-spectator");
  require(grid.cellCount() == 2, "p1 & p2 share (0,0), p3 in (2,-2)");

  // Idempotent add updates state without duplicating.
  p2->setPos(25.0, 64.0, 25.0);
  grid.add(*p2);
  require(grid.size() == 3, "idempotent add keeps size 3");

  // Spectator toggle updates count.
  p2->spectator = true;
  grid.updateSpectator(*p2);
  require(grid.nonSpectatorCount() == 2, "spectator decrements count");
  require(grid.hasNonSpectatorPlayers(), "still has non-spectators");

  // Move p3 across multiple 64x64 cell boundaries.
  p3->position = Vec3{-130.0, 64.0, 195.0};
  grid.updatePosition(*p3);
  require(grid.cellCount() == 2, "old cell erased when p3 moved out");
  require(grid.nearestNonSpectatorPlayer(Vec3{-131.0, 64.0, 195.0}, 5.0) == p3.get(),
          "p3 found in new cell (-3, 3)");

  // Swap-remove middle element (p2 at idx 1 -> p3 at idx 2 moves into idx 1).
  grid.remove(*p2);
  require(grid.size() == 2, "size after removing middle element");
  require(grid.nonSpectatorCount() == 2, "nonSpectatorCount unchanged");
  require(grid.nearestNonSpectatorPlayer(Vec3{-131.0, 64.0, 195.0}, 5.0) == p3.get(),
          "moved entry p3 still indexed accurately after swap-remove");

  // Swap-remove first element (p1 at idx 0 -> p3 moves into idx 0, same-cell vs cross-cell).
  grid.remove(*p1);
  require(grid.size() == 1, "size after removing p1");
  require(grid.cellCount() == 1, "only p3 cell remains");
  require(grid.nearestNonSpectatorPlayer(Vec3{-131.0, 64.0, 195.0}, 5.0) == p3.get(),
          "p3 still found after second swap-remove");

  // Remove last remaining element -> empty cell cleanup.
  grid.remove(*p3);
  require(grid.empty(), "grid empty");
  require(grid.cellCount() == 0, "all cell buckets erased when empty");
  require(!grid.hasNonSpectatorPlayers(), "no non-spectator players");
}

void testRandomizedEquivalence() {
  World world(-64, 320);
  std::mt19937_64 rng(2610042ULL);
  std::uniform_real_distribution<double> coordDist(-1000.0, 1000.0);
  std::uniform_real_distribution<double> yDist(-60.0, 250.0);
  std::uniform_int_distribution<int> specDist(0, 4);

  constexpr int kPlayerCount = 120;
  std::vector<std::shared_ptr<ServerPlayer>> players;
  players.reserve(kPlayerCount);
  PlayerSpatialGrid grid;

  for (int i = 0; i < kPlayerCount; ++i) {
    auto p = std::make_shared<ServerPlayer>(
        world, Vec3{coordDist(rng), yDist(rng), coordDist(rng)},
        "p" + std::to_string(i));
    p->id = i + 1;
    p->spectator = (specDist(rng) == 0);
    players.push_back(p);
    grid.add(*p);
  }

  // Move 30 players and remove 10 players to exercise cell migration & swap-remove.
  for (int i = 0; i < 30; ++i) {
    players[i]->position = Vec3{coordDist(rng), yDist(rng), coordDist(rng)};
    grid.updatePosition(*players[i]);
  }
  for (int i = 10; i < 20; ++i) {
    grid.remove(*players[i]);
    players[i]->discard();
  }
  // Toggle spectator via refreshAll on a few players.
  for (int i = 25; i < 30; ++i) {
    players[i]->spectator = !players[i]->spectator;
  }
  grid.refreshAll();

  const auto bruteNearest = [&](Vec3 pos, double maxDist) -> Entity * {
    double best = -1.0;
    std::size_t bestIdx = 0;
    Entity *res = nullptr;
    const auto &entries = grid.entries();
    for (std::size_t i = 0; i < entries.size(); ++i) {
      Entity *e = entries[i].entity;
      if (!e || e->isRemoved() || e->isSpectator())
        continue;
      const double dx = e->position.x - pos.x;
      const double dy = e->position.y - pos.y;
      const double dz = e->position.z - pos.z;
      const double d2 = dx * dx + dy * dy + dz * dz;
      if ((maxDist < 0.0 || d2 < maxDist * maxDist) &&
          (best < 0.0 || d2 < best || (d2 == best && i < bestIdx))) {
        best = d2;
        bestIdx = i;
        res = e;
      }
    }
    return res;
  };

  std::uniform_real_distribution<double> queryXZ(-1200.0, 1200.0);
  const std::vector<double> radii = {0.0, 16.0, 64.0, 128.0, 350.0};

  for (int q = 0; q < 500; ++q) {
    const Vec3 qPos{queryXZ(rng), yDist(rng), queryXZ(rng)};

    // 1. Unbounded nearest (uses Chebyshev ring search since size > 32).
    Entity *expectedUnbounded = bruteNearest(qPos, -1.0);
    Entity *actualUnbounded = grid.nearestNonSpectatorPlayer(qPos, -1.0);
    require(actualUnbounded == expectedUnbounded,
            "unbounded nearestNonSpectatorPlayer mismatch");

    // 2. Bounded nearest + inRadius + anyWithin for each test radius.
    for (const double r : radii) {
      Entity *expectedBounded = bruteNearest(qPos, r);
      Entity *actualBounded = grid.nearestNonSpectatorPlayer(qPos, r);
      require(actualBounded == expectedBounded,
              "bounded nearestNonSpectatorPlayer mismatch");

      std::set<Entity *> expectedWithinStrict;
      std::set<Entity *> expectedRadiusIncl;
      for (const auto &entry : grid.entries()) {
        Entity *e = entry.entity;
        if (!e || e->isRemoved() || e->isSpectator())
          continue;
        const double dx = e->position.x - qPos.x;
        const double dy = e->position.y - qPos.y;
        const double dz = e->position.z - qPos.z;
        const double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < r * r)
          expectedWithinStrict.insert(e);
        if (d2 <= r * r)
          expectedRadiusIncl.insert(e);
      }

      const bool actualAny = grid.anyNonSpectatorPlayerWithin(qPos, r);
      require(actualAny == !expectedWithinStrict.empty(),
              "anyNonSpectatorPlayerWithin mismatch");

      std::set<Entity *> actualRadiusIncl;
      grid.forEachNonSpectatorPlayerInRadius(qPos, r, [&](Entity &e) {
        actualRadiusIncl.insert(&e);
      });
      require(actualRadiusIncl == expectedRadiusIncl,
              "forEachNonSpectatorPlayerInRadius mismatch");
    }

    // 3. 2D XZ box query equivalence.
    const double halfBox = 128.0;
    std::set<Entity *> expectedBox;
    for (const auto &entry : grid.entries()) {
      Entity *e = entry.entity;
      if (!e || e->isRemoved() || e->isSpectator())
        continue;
      if (e->position.x >= qPos.x - halfBox &&
          e->position.x <= qPos.x + halfBox &&
          e->position.z >= qPos.z - halfBox &&
          e->position.z <= qPos.z + halfBox) {
        expectedBox.insert(e);
      }
    }
    std::set<Entity *> actualBox;
    grid.forEachNonSpectatorPlayerInBoxXZ(
        qPos.x - halfBox, qPos.x + halfBox, qPos.z - halfBox, qPos.z + halfBox,
        [&](Entity &e) { actualBox.insert(&e); });
    require(actualBox == expectedBox,
            "forEachNonSpectatorPlayerInBoxXZ mismatch");
  }
}

void testWorldIntegration() {
  World world(-64, 320);
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  world.loadChunk(10, 0);

  auto player = std::make_shared<ServerPlayer>(
      world, Vec3{63.5, 64.0, 8.0}, "Runner");
  world.addEntity(player);
  require(world.playerGrid().size() == 1, "world added player to grid");
  require(world.hasNonSpectatorPlayers(), "world has non-spectator player");
  require(world.anyPlayerCloseEnoughForFireSpread(Pos{64, 64, 8}),
          "fire spread sees nearby player");

  // Spawn a zombie near (8, 64, 8); player at 63.5 is 55.5 blocks away (< 128 -> stays alive).
  auto zombie = createMob(world, "minecraft:zombie");
  require(zombie != nullptr, "zombie created");
  zombie->setPos(8.0, 64.0, 8.0);
  world.addEntity(zombie);
  zombie->checkDespawn(world);
  require(!zombie->isRemoved(), "zombie stays when player is 55.5 blocks away");

  // Move player via setPos across multiple 64x64 cells (> 128 blocks away).
  player->setPos(170.5, 64.0, 8.0);
  require(world.getNearestPlayer(Vec3{170.0, 64.0, 8.0}, 4.0) == player.get(),
          "getNearestPlayer reflects setPos across 64x64 cell boundary immediately");
  require(world.getNearestPlayer(Vec3{63.0, 64.0, 8.0}, 10.0) == nullptr,
          "old cell no longer returns moved player");
  require(!world.anyPlayerCloseEnoughForFireSpread(Pos{8, 64, 8}),
          "fire spread sees player moved away immediately");
  require(world.anyPlayerCloseEnoughForFireSpread(Pos{170, 64, 8}),
          "fire spread sees player at new cell immediately");

  // Mob::checkDespawn immediately sees player is > 128 blocks away.
  zombie->checkDespawn(world);
  require(zombie->isRemoved(),
          "Mob::checkDespawn despawns mob when player moved > 128 blocks");

  // Spectator toggle & restore.
  player->setSpectator(true);
  require(!world.hasNonSpectatorPlayers(),
          "setSpectator(true) updates grid immediately");
  require(world.getNearestPlayer(Vec3{170.0, 64.0, 8.0}, -1.0) == nullptr,
          "spectator excluded from getNearestPlayer");
  player->setSpectator(false);
  require(world.hasNonSpectatorPlayers(),
          "setSpectator(false) restores grid immediately");

  // Detach & discard lifecycle.
  require(world.detachEntityForDimensionTransfer(player),
          "detachEntityForDimensionTransfer succeeds");
  require(world.playerGrid().empty(),
          "detach removes player from grid");
  world.addEntity(player);
  require(world.playerGrid().size() == 1, "re-add restores player to grid");
  player->discard();
  require(world.playerGrid().empty(), "discard removes player from grid");
}

} // namespace

int main() {
  testCellCoordinates();
  testCrudAndSwapRemove();
  testRandomizedEquivalence();
  testWorldIntegration();
  std::cout << "player_spatial_grid_tests passed\n";
  return 0;
}
