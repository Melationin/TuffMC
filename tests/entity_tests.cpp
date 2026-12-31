#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/chunk/storage.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_observers.hpp"

using namespace tuff;

namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}
bool close(double a, double b, double eps = 1.0e-6) {
  return std::abs(a - b) <= eps;
}
World floorWorld() {
  World world;
  for (int x = -2; x <= 2; ++x)
    for (int z = -2; z <= 2; ++z)
      world.loadChunk(x, z);
  for (int x = -2; x <= 2; ++x)
    for (int z = -2; z <= 2; ++z)
      world.rawSetBlock({x, 63, z}, defaultState("smooth_stone"));
  world.setSeed(12345);
  return world;
}
void run(World &world, int ticks) {
  for (int i = 0; i < ticks; ++i)
    world.tick();
}
ItemEntity *itemAt(World &world, std::size_t index = 0) {
  std::size_t seen = 0;
  for (auto &entity : world.entities)
    if (auto *item = dynamic_cast<ItemEntity *>(entity.get())) {
      if (seen++ == index)
        return item;
    }
  return nullptr;
}
PrimedTnt *tntAt(World &world, std::size_t index = 0) {
  std::size_t seen = 0;
  for (auto &entity : world.entities)
    if (auto *tnt = dynamic_cast<PrimedTnt *>(entity.get())) {
      if (seen++ == index)
        return tnt;
    }
  return nullptr;
}
Minecart *minecartAt(World &world, std::size_t index = 0) {
  std::size_t seen = 0;
  for (auto &entity : world.entities)
    if (auto *cart = dynamic_cast<Minecart *>(entity.get())) {
      if (seen++ == index)
        return cart;
    }
  return nullptr;
}
void itemPhysics() {
  auto world = floorWorld();
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 66.0, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  world.addEntity(item);
  item->pickupDelay = 0;
  run(world, 30);
  require(!item->isRemoved(), "item survives fall");
  require(close(item->position.y, 64.0), "item rests on the full block top");
  require(item->onGround, "item reports onGround");
  require(item->age == 30, "item age advances once per tick");
  // The stationary-on-ground branch in ItemEntity.tick skips move(), so the
  // gravity applied before that branch remains in the velocity until the next
  // 4-tick movement branch. Position must still stay on the floor.
  require(item->position.y >= 64.0 - 1.0e-9,
          "stationary item does not sink through the floor");
  // Carpet is 1/16 high and supplies a supporting collision shape.
  World carpet;
  carpet.loadChunk(0, 0);
  carpet.rawSetBlock({0, 63, 0}, defaultState("smooth_stone"));
  carpet.rawSetBlock({0, 64, 0}, defaultState("white_carpet"));
  auto onCarpet = std::make_shared<ItemEntity>(
      carpet, Vec3{0.5, 66.0, 0.5}, itemStack("minecraft:red_carpet", 1),
      Vec3{0, 0, 0});
  carpet.addEntity(onCarpet);
  for (int i = 0; i < 30; ++i)
    carpet.tick();
  require(close(onCarpet->position.y, 64.0 + 1.0 / 16.0),
          "item rests on carpet height");
}
void itemMerging() {
  auto world = floorWorld();
  auto a = std::make_shared<ItemEntity>(world, Vec3{0.5, 64.0, 0.5},
                                        itemStack("minecraft:smooth_stone", 1),
                                        Vec3{0, 0, 0});
  auto b = std::make_shared<ItemEntity>(world, Vec3{0.7, 64.0, 0.5},
                                        itemStack("minecraft:smooth_stone", 1),
                                        Vec3{0, 0, 0});
  a->pickupDelay = b->pickupDelay = 0;
  world.addEntity(a);
  world.addEntity(b);
  run(world, 40);
  auto *merged = itemAt(world);
  require(merged && merged->item.count == 2 && world.entities.size() == 1,
          "stackable item entities merge");
  // A stack at max size does not merge further.
  World full = floorWorld();
  auto c = std::make_shared<ItemEntity>(full, Vec3{0.5, 64.0, 0.5},
                                        itemStack("minecraft:smooth_stone", 64),
                                        Vec3{0, 0, 0});
  full.addEntity(c);
  full.entitiesIn(c->boundingBox());
  require(c->item.count == 64 && c->item.maxStackSize() == 64,
          "full stack remains full");
}
void itemRegistryAndDrops() {
  require(itemType("minecraft:white_carpet") &&
              itemType("minecraft:white_carpet")->maxStackSize == 64,
          "block item registered with max stack 64");
  require(itemType("minecraft:minecart") &&
              itemType("minecraft:minecart")->maxStackSize == 1,
          "minecart item max stack is one");
  require(itemType("minecraft:water") == nullptr, "fluid has no item");
  auto grass = blockDrops(defaultState("grass_block"));
  require(grass.size() == 1 && grass[0].id() == "minecraft:dirt",
          "grass block drops dirt with an empty tool");
  require(blockDrops(defaultState("glass")).empty(),
          "glass needs Silk Touch and drops nothing");
  require(blockDrops(defaultState("piston_head")).empty(),
          "piston head has no item drop");
  auto rail = blockDrops(defaultState("rail"));
  require(rail.size() == 1 && rail[0].id() == "minecraft:rail",
          "rail drops itself");
  require(blockDrops(defaultState("tnt").with("unstable", "true")).empty(),
          "unstable TNT does not drop");
  auto wireDrop = blockDrops(defaultState("redstone_wire"));
  require(wireDrop.size() == 1 && wireDrop[0].id() == "minecraft:redstone",
          "redstone_wire drops minecraft:redstone");
  auto wallTorchDrop = blockDrops(defaultState("redstone_wall_torch"));
  require(wallTorchDrop.size() == 1 &&
              wallTorchDrop[0].id() == "minecraft:redstone_torch",
          "redstone_wall_torch drops minecraft:redstone_torch");
  require(blockItem(defaultState("wall_torch")) == "minecraft:torch",
          "wall_torch maps to torch item");
  require(blockItem(defaultState("water_cauldron")) == "minecraft:cauldron",
          "water_cauldron maps to cauldron item");
  require(blockItem(defaultState("fire")).empty(),
          "fire has no item representation");
  // 26.1 VanillaBlockLoot tool-less / water-wash / shape-destroy rules:
  require(blockDrops(defaultState("snow")).empty(),
          "snow drops nothing without entity/shovel");
  require(blockDrops(defaultState("powder_snow")).empty(),
          "powder_snow drops nothing");
  require(blockDrops(defaultState("vine")).empty(),
          "vine drops nothing without shears");
  require(blockDrops(defaultState("seagrass")).empty(),
          "seagrass drops nothing without shears");
  require(blockDrops(defaultState("tall_seagrass")).empty(),
          "tall_seagrass drops nothing without shears");
  require(blockDrops(defaultState("oak_leaves")).empty(),
          "leaves do not drop themselves without shears/silk touch");
  require(blockDrops(defaultState("short_grass")).empty(),
          "short_grass never drops short_grass without shears");
  require(blockDrops(defaultState("tall_grass").with("half", "upper")).empty(),
          "upper tall_grass never drops");
  require(blockDrops(defaultState("rose_bush").with("half", "upper")).empty(),
          "upper double flower never drops");
  auto lowerRose = blockDrops(defaultState("rose_bush").with("half", "lower"));
  require(lowerRose.size() == 1 && lowerRose[0].id() == "minecraft:rose_bush",
          "lower double flower drops itself");
  {
    Random rng(42);
    int seedHits = 0;
    for (int i = 0; i < 400; ++i) {
      auto d = blockDrops(defaultState("short_grass"), &rng);
      if (!d.empty()) {
        require(d.size() == 1 && d[0].id() == "minecraft:wheat_seeds" &&
                    d[0].count == 1,
                "short_grass random drop must be 1 wheat_seeds");
        ++seedHits;
      }
    }
    require(seedHits > 20 && seedHits < 90,
            "short_grass seed drop rate near 12.5%");
    int tallUpperHits = 0;
    int tallLowerHits = 0;
    for (int i = 0; i < 400; ++i) {
      if (!blockDrops(defaultState("tall_grass").with("half", "upper"), &rng)
               .empty())
        ++tallUpperHits;
      auto d = blockDrops(defaultState("tall_grass").with("half", "lower"), &rng);
      if (!d.empty()) {
        require(d.size() == 1 && d[0].id() == "minecraft:wheat_seeds",
                "tall_grass lower drop must be wheat_seeds");
        ++tallLowerHits;
      }
    }
    require(tallUpperHits == 0 && tallLowerHits > 20 && tallLowerHits < 90,
            "tall_grass drops wheat_seeds only from lower half");
    int stickHits = 0;
    for (int i = 0; i < 60; ++i) {
      auto d = blockDrops(defaultState("dead_bush"), &rng);
      if (!d.empty()) {
        require(d.size() == 1 && d[0].id() == "minecraft:stick" &&
                    d[0].count >= 1 && d[0].count <= 2,
                "dead_bush drops 1..2 sticks");
        ++stickHits;
      }
    }
    require(stickHits > 15, "dead_bush drops sticks");
  }
}
void itemFluids() {
  World water;
  // Load 1-block horizontal halo around (0, 62, 0) (EntityFluidInteraction.java:42).
  for (int cx = -1; cx <= 0; ++cx)
    for (int cz = -1; cz <= 0; ++cz)
      water.loadChunk(cx, cz);
  water.rawSetBlock({0, 62, 0}, defaultState("water"));
  auto wet = std::make_shared<ItemEntity>(
      water, Vec3{0.5, 62.5, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  water.addEntity(wet);
  water.tick();
  require(wet->isInWater(water), "item detects water");
  World lava;
  for (int cx = -1; cx <= 0; ++cx)
    for (int cz = -1; cz <= 0; ++cz)
      lava.loadChunk(cx, cz);
  lava.rawSetBlock({0, 61, 0}, defaultState("smooth_stone"));
  lava.rawSetBlock({0, 62, 0}, defaultState("lava"));
  auto hot = std::make_shared<ItemEntity>(
      lava, Vec3{0.5, 62.1, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  lava.addEntity(hot);
  lava.tick();
  lava.tick();
  require(hot->isRemoved() || hot->health < 5, "lava damages item entities");
}
void horizontalCollision() {
  auto world = floorWorld();
  world.rawSetBlock({1, 64, 0}, defaultState("smooth_stone"));
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 64.0, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{1.0, 0, 0});
  world.addEntity(item);
  world.tick();
  require(item->position.x <= 0.875 + 1.0e-9,
          "item AABB stops at the wall face");
  require(item->horizontalCollision, "horizontal collision is reported");
  world.rawSetBlock({1, 64, 0}, defaultState("air"));
  const auto before = item->position.x;
  item->move(world, Vec3{1.0, 0, 0});
  require(close(item->position.x, before + 1.0) && !item->horizontalCollision,
          "subsequent movement clears collision boxes from the previous move");
}
void collisionShapesOutsideTheirBlock() {
  World world;
  world.loadChunk(-1, 0);
  world.loadChunk(0, 0);
  world.rawSetBlock({1, 64, 0}, defaultState("cobblestone_wall"));
  auto item = std::make_shared<ItemEntity>(world, Vec3{0.5, 65.125, 0.5},
                                           itemStack("white_carpet"), Vec3{});
  item->move(world, {1, 0, 0});
  require(close(item->position.x, 1.125) && item->horizontalCollision,
          "wall's upper half collides above its owning block cell");
  require(!world.noCollision({1.4, 65.1, 0.4, 1.6, 65.3, 0.6}),
          "wall's upper half also participates in overlap queries");

  world.rawSetBlock({1, 64, 0},
                    defaultState("moving_piston").with("facing", "east"));
  auto moving = std::make_shared<PistonMovingBlockEntity>(
      PistonMovingBlockEntity{{1, 64, 0},
                              defaultState("smooth_stone"),
                              Direction::East,
                              true,
                              false});
  moving->progress = 0.5f;
  world.setPistonEntity({1, 64, 0}, moving);
  item->setPos(0, 64.2, 0.5);
  item->move(world, {0.5, 0, 0});
  require(close(item->position.x, 0.375) && item->horizontalCollision,
          "moving block collides in the cell before its owning position");
  require(!world.noCollision({0.6, 64.2, 0.4, 0.8, 64.4, 0.6}),
          "moving block's offset shape participates in overlap queries");
}
void itemMovementSupport() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 63, 0}, defaultState("slime_block"));
  world.rawSetBlock({0, 64, 0}, defaultState("white_carpet"));
  auto item = std::make_shared<ItemEntity>(world, Vec3{0.5, 64.0625, 0.5},
                                           itemStack("white_carpet"),
                                           Vec3{0.1, -0.04, 0});
  world.addEntity(item);
  world.tick();
  require(item->onGround && close(item->position.y, 64.0625),
          "carpet supplies the collision surface");
  // getOnPosLegacy(.2) also sees the slime: its landing bounce is applied
  // before stepOn, and that resulting Y velocity sets the stepOn slowdown.
  require(close(item->deltaMovement.x,
                0.1 * (0.4 + 0.08 * 0.8 * 0.2) * 0.8f * 0.98f),
          "item on carpet uses underlying slime friction after stepOn");

  world.rawSetBlock({0, 63, 0}, defaultState("honey_block"));
  item->setPos(0.5, 64.0625, 0.5);
  item->setDeltaMovement(0.1, 0, 0);
  item->move(world, {0.1, 0, 0});
  require(close(item->deltaMovement.x, 0.1 * 0.4f),
          "item movement also uses underlying honey speed factor");
}
void escapeThroughEmptyCollision() {
  World world;
  world.loadChunk(0, 0);
  for (auto direction : {Direction::North, Direction::South, Direction::West,
                         Direction::East, Direction::Up})
    world.rawSetBlock(Pos{1, 64, 1}.relative(direction),
                      defaultState("smooth_stone"));
  world.rawSetBlock({1, 64, 1}, defaultState("smooth_stone"));
  world.rawSetBlock({2, 64, 1}, defaultState("rail"));
  ItemEntity item(world, {1.5, 64.0, 1.5}, itemStack("white_carpet"), {});
  item.getRandom().setSeed(42);
  Random expected(42);
  const float speed = expected.nextFloat() * 0.2f + 0.1f;
  item.moveTowardsClosestSpace(world, 1.5, 64.125, 1.5);
  require(item.deltaMovement.x == speed && close(item.deltaMovement.y, 0) &&
              close(item.deltaMovement.z, 0),
          "empty rail collision is a valid exit from an embedded block");
}
void slimeBounce() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 63, 0}, defaultState("slime_block"));
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 67.0, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  world.addEntity(item);
  bool bounced = false;
  for (int i = 0; i < 30; ++i) {
    world.tick();
    bounced |= item->deltaMovement.y > 0.01;
  }
  require(bounced, "simple entities bounce on slime blocks");
  require(item->position.y >= 64.0 - 1.0e-6,
          "slime bounce does not sink through the block");
}
void itemLifetime() {
  auto world = floorWorld();
  auto item = std::make_shared<ItemEntity>(world, Vec3{0.5, 64.0, 0.5},
                                           itemStack("minecraft:tnt", 1),
                                           Vec3{0, 0, 0});
  item->age = 5999;
  world.addEntity(item);
  run(world, 1);
  require(item->isRemoved(), "item despawns at age 6000");
}
void fractionalItemDamage() {
  World world;
  ItemEntity item(world, {0.5, 64.0, 0.5}, itemStack("white_carpet"), {});
  require(item.hurt(world, DamageKind::Explosion, 0.25f) && item.health == 4,
          "fractional item damage truncates the resulting health");
  require(item.hurt(world, DamageKind::Explosion, 3.25f) && item.isRemoved(),
          "fractional damage can reduce the resulting health to zero");
}
void tntBlockPriming() {
  auto world = floorWorld();
  world.rawSetBlock({-1, 64, 0}, defaultState("redstone_block"));
  world.setBlock({0, 64, 0}, defaultState("tnt"));
  require(isAirState(world.getBlock({0, 64, 0})),
          "powered TNT block is removed");
  require(tntAt(world) != nullptr, "primed TNT entity exists");
  require(tntAt(world)->fuse == 80, "default TNT fuse is 80");
  require(world.log.size() >= 1, "priming is observable");
}
void tntDisabledRule() {
  auto world = floorWorld();
  world.rules.tntExplodes = false;
  world.rawSetBlock({-1, 64, 0}, defaultState("redstone_block"));
  world.setBlock({0, 64, 0}, defaultState("tnt"));
  require(world.getBlock({0, 64, 0}).name() == "minecraft:tnt",
          "disabled TNT rule keeps the block");
  require(tntAt(world) == nullptr, "disabled TNT rule spawns no entity");
}
void tntExplosion() {
  auto world = floorWorld();
  world.rawSetBlock({1, 64, 0}, defaultState("obsidian"));
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  tnt->fuse = 1;
  world.addEntity(tnt);
  run(world, 1);
  require(tnt->isRemoved(), "exploded TNT entity is removed");
  require(world.getBlock({1, 64, 0}).name() == "minecraft:obsidian",
          "obsidian survives a power-4 explosion");
  require(isAirState(world.getBlock({0, 63, 0})),
          "floor below the explosion is destroyed");
  bool dropped = false;
  for (auto &entity : world.entities)
    if (auto *item = dynamic_cast<ItemEntity *>(entity.get()))
      dropped |= item->item.id() == "minecraft:smooth_stone";
  require(dropped, "destroyed blocks produce real item entities");
  require(!world.log.empty(), "explosion is observable");
}
void protocolPlayerEntityIdsShareOneMonotonicNamespace() {
  World world;
  world.loadChunk(0, 0);
  const int playerA = world.allocateEntityId();
  auto first = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 64.0, 0.5}, itemStack("minecraft:stone", 1));
  world.addEntity(first);
  const int playerB = world.allocateEntityId();
  auto second = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 64.0, 0.5}, itemStack("minecraft:stone", 1));
  world.addEntity(second);
  require(playerA != first->id && playerB != first->id &&
              playerB != second->id && first->id != second->id &&
              playerA != playerB,
          "protocol players and World entities have disjoint live IDs");
  world.removeEntity(first);
  const int laterPlayer = world.allocateEntityId();
  require(laterPlayer != playerA && laterPlayer != playerB &&
              laterPlayer != first->id && laterPlayer != second->id,
          "entity and connection churn cannot reuse an allocated ID");
}

void denseExplosion() {
  // Low-resistance solid in every direction, so the ray shell covers ~1,400
  // distinct cells instead of the handful an air burst touches. Every other
  // explosion test detonates in open air; this one also pins down how far a
  // power-4 blast reaches into a solid mass.
  World world;
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z)
      world.loadChunk(x, z);
  for (int x = -8; x <= 8; ++x)
    for (int y = 56; y <= 72; ++y)
      for (int z = -8; z <= 8; ++z)
        world.rawSetBlock({x, y, z}, defaultState("sand"));
  world.setSeed(4242);
  world.explode(nullptr, {0.5, 64.5, 0.5}, 4.0f, false);
  int removed = 0;
  for (int x = -8; x <= 8; ++x)
    for (int y = 56; y <= 72; ++y)
      for (int z = -8; z <= 8; ++z)
        removed += isAirState(world.getBlock({x, y, z})) ? 1 : 0;
  require(isAirState(world.getBlock({0, 64, 0})),
          "an explosion inside sand destroys the cell it starts in");
  // 180 cells on this seed; the band tolerates float drift without hiding a
  // blast that stops short of its cell radius or leaks past it.
  require(removed > 150 && removed < 220,
          "an explosion inside sand destroys the expected ball of blocks");
}
void explosionRayRandomConsumption() {
  World world;
  world.setSeed(123);
  Random expected(123);
  // Even zero-strength explosions consume one random float for every shell
  // ray. Check both the first table initialization and a subsequent reuse.
  for (int pass = 0; pass < 2; ++pass) {
    world.explode(nullptr, {-0.5, 64, -0.5}, 0.0f, false);
    for (int i = 0; i < 1352; ++i)
      expected.nextFloat();
    require(world.random.nextInt() == expected.nextInt(),
            "precomputed explosion rays preserve random stream consumption");
    require(world.entities.empty() && world.allBlocks().empty(),
            "zero-strength rays do not create or destroy blocks/entities");
  }
}
void tntChain() {
  auto world = floorWorld();
  for (int x = -1; x <= 1; ++x)
    world.rawSetBlock({x, 64, 0}, defaultState("tnt"));
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  tnt->fuse = 1;
  world.addEntity(tnt);
  run(world, 1);
  require(tntAt(world) != nullptr,
          "explosion primes neighbouring TNT blocks as entities");
  require(isAirState(world.getBlock({1, 64, 0})),
          "neighbouring TNT block is consumed");
}
void itemExplosionDamage() {
  auto world = floorWorld();
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{1.0, 64.0, 0.5}, itemStack("minecraft:white_carpet", 1),
      Vec3{0, 0, 0});
  world.addEntity(item);
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  tnt->fuse = 1;
  world.addEntity(tnt);
  run(world, 1);
  require(item->isRemoved() || item->health < 5,
          "explosion damages item entities");
}
void minecartExplosion() {
  auto world = floorWorld();
  auto cart = std::make_shared<Minecart>(world, Vec3{1.5, 64.0, 0.5});
  world.addEntity(cart);
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
  tnt->fuse = 1;
  world.addEntity(tnt);
  run(world, 1);
  require(cart->isRemoved(), "explosion destroys a minecart above 40 damage");
  bool dropped = false;
  for (auto &entity : world.entities)
    if (auto *item = dynamic_cast<ItemEntity *>(entity.get()))
      dropped |= item->item.id() == "minecraft:minecart";
  require(dropped, "destroyed minecart leaves a minecart item entity");
}
void fallingBlock() {
  World rngWorld(-64, 320);
  const auto rngBefore = [&] {
    auto probe = rngWorld.random;
    return probe.nextLong();
  }();
  auto restored = std::make_shared<FallingBlockEntity>(
      rngWorld, Vec3{0.5, 20.0, 0.5}, defaultState("sand"));
  restored->uuid = {12, 34, 56, 78};
  rngWorld.addEntity(restored);
  const auto rngAfter = [&] {
    auto probe = rngWorld.random;
    return probe.nextLong();
  }();
  require(rngAfter == rngBefore,
          "falling block install does not consume World random");

  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 60, 0}, defaultState("smooth_stone"));
  auto *entity =
      FallingBlockEntity::fall(world, {0, 64, 0}, defaultState("smooth_stone"));
  require(entity != nullptr, "falling block entity created");
  int landingPackets = 0;
  world.observers().fallingBlockLandObserver = [&](int id, Pos pos, const BlockState &state) {
    require(id == entity->id, "landing correction identifies the tracked entity");
    require(!entity->isRemoved(), "landing correction precedes entity discard");
    require(pos == Pos{0, 61, 0} && state == world.getBlock(pos),
            "landing correction observes the current final world state");
    ++landingPackets;
  };
  for (int i = 0; i < 30; ++i)
    world.tick();
  require(world.getBlock({0, 61, 0}).name() == "minecraft:smooth_stone",
          "falling block lands at the first free position");
  require(world.entities.empty(), "landed falling block entity is removed");
  require(landingPackets == 1, "successful landing sends one immediate correction");
}
void sandPistonCompletion() {
  World world;
  world.loadChunk(0, 0);
  Pos destination{4, 65, 4};
  world.rawSetBlock({4, 60, 4}, defaultState("smooth_stone"));
  world.rawSetBlock(destination, defaultState("moving_piston").with("facing", "east"));
  auto moving = std::make_shared<PistonMovingBlockEntity>();
  moving->pos = destination;
  moving->movedState = defaultState("sand");
  moving->direction = Direction::East;
  moving->source = false;
  moving->extending = true;
  moving->progress = 1;
  world.setPistonEntity(destination, moving);
  world.tick();
  require(world.getBlock(destination).name() == "minecraft:sand",
          "completed moving piston installs sand");
  require(world.hasScheduledTick(destination, "sand"),
          "piston completion shape query and onPlace schedule sand gravity");
  world.tick();
  require(world.entities.empty(), "sand waits two ticks after piston completion");
  world.tick();
  require(world.getBlock(destination).name() == "minecraft:air" &&
              world.entities.size() == 1,
          "sand starts falling in scheduled phase after piston completion");

  World obstructed;
  obstructed.loadChunk(0, 0);
  obstructed.rawSetBlock({4, 63, 4}, defaultState("smooth_stone"));
  obstructed.rawSetBlock({4, 64, 4}, defaultState("white_carpet"));
  FallingBlockEntity::fall(obstructed, {4, 67, 4}, defaultState("sand"));
  int corrections = 0;
  obstructed.observers().fallingBlockLandObserver = [&](int, Pos, const BlockState &) { ++corrections; };
  for (int i = 0; i < 30; ++i) obstructed.tick();
  bool droppedSand = false;
  for (auto &entry : obstructed.entities) {
    require(!dynamic_cast<FallingBlockEntity *>(entry.get()),
            "sand landing in a nonreplaceable carpet cell breaks");
    if (auto *item = dynamic_cast<ItemEntity *>(entry.get()))
      droppedSand |= item->item.id() == "minecraft:sand" && item->item.count == 1;
  }
  require(droppedSand && corrections == 0,
          "failed sand landing drops an item and sends no placement correction");
}
void minecartFall() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 60, 0}, defaultState("smooth_stone"));
  auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 66.0, 0.5});
  world.addEntity(cart);
  for (int i = 0; i < 30; ++i)
    world.tick();
  require(close(cart->position.y, 61.0, 1.0e-4),
          "off-track minecart rests on the floor");
  require(cart->onGround, "minecart reports onGround");
}
void minecartFluidTiming() {
  World world;
  world.loadChunk(0, 0);
  // The north-west bend projects the cart briefly over the adjacent wet
  // rail. Vanilla 26.1 does not apply water drag at the projected position.
  world.rawSetBlock({5, 64, 5}, defaultState("rail").with("shape", "north_west"));
  world.rawSetBlock({4, 64, 4}, defaultState("powered_rail")
                                     .with("powered", "true")
                                     .with("waterlogged", "true"));
  auto cart = std::make_shared<MinecartHopper>(
      world, Vec3{5.5, 64.0625, 5.18793547249222});
  for (int slot = 0; slot < 4; ++slot)
    cart->setContainerItem(slot, itemStack("minecraft:hopper_minecart", 1));
  cart->setContainerItem(4, itemStack("minecraft:gold_nugget", 1));
  cart->deltaMovement = {0, 0, 0.7979655829735532};
  world.addEntity(cart);
  world.tick();
  require(close(cart->position.x, 5.0060322637539) &&
              close(cart->position.z, 5.49396773624611) &&
              close(cart->deltaMovement.z, 0.5546547006017424),
          "rail snapping must not resample water during the move");
  require(!cart->isInWater() && !cart->isFirstTick(),
          "cart finishes the bend dry");

  World wet;
  wet.loadChunk(0, 0);
  for (int z = 4; z <= 6; ++z)
    wet.rawSetBlock({4, 64, z}, defaultState("rail").with("waterlogged", "true"));
  auto entering = std::make_shared<Minecart>(wet, Vec3{4.5, 64.0625, 4.5});
  entering->deltaMovement = {0, 0, 0.5};
  wet.addEntity(entering);
  wet.tick();
  require(entering->isInWater() && close(entering->position.z, 4.9) &&
              close(entering->deltaMovement.z, 0.48),
          "first tick samples water after rail movement");
  wet.tick();
  require(close(entering->position.z, 5.1) &&
              close(entering->deltaMovement.z, 0.48 * 0.96 * 0.95f),
          "next tick uses the cached water speed cap and drag");
}

void hopperVehicleInsertionOrder() {
  World world;
  world.loadChunk(0, 0);
  MinecartHopper cart(world, Vec3{4.5, 64.0625, 4.5});
  auto nuggets = [](int n) { return itemStack("minecraft:gold_nugget", n); };

  // The filter releases one filler slot at a time, back to front. Each
  // incoming nugget belongs in the newly opened slot, not in a later stack.
  for (int i = 0; i < 5; ++i)
    cart.setContainerItem(i, itemStack("minecraft:netherite_sword", 1));
  for (int i = 4; i >= 0; --i) {
    cart.setContainerItem(i, {});
    require(cart.addItemToContainer(world, nuggets(1)).empty(),
            "newly released slot accepts a nugget");
    for (int k = i; k < 5; ++k)
      require(cart.getContainerItem(k).is(Items::GOLD_NUGGET) &&
                  cart.getContainerItem(k).count == 1,
              "a later matching stack must not bypass an empty slot");
  }
  auto flesh = cart.addItemToContainer(world, itemStack("minecraft:rotten_flesh", 64));
  require(flesh.count == 64, "five seeded slots reject rotten flesh");
  cart.setContainerItem(0, nuggets(63));
  cart.setContainerItem(1, {});
  require(cart.addItemToContainer(world, nuggets(4)).empty() &&
              cart.getContainerItem(0).count == 64 &&
              cart.getContainerItem(1).count == 3 &&
              cart.getContainerItem(2).count == 1,
          "merge the first stack then insert the rest into the next empty slot");
  for (int i = 1; i < 5; ++i)
    cart.setContainerItem(i, nuggets(64));
  cart.setContainerItem(3, nuggets(62));
  require(cart.addItemToContainer(world, nuggets(5)).count == 3 &&
              cart.getContainerItem(3).count == 64,
          "a partial transfer returns only the unplaced items");
}

void minecartIntakeAndCargo() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({4, 63, 4}, defaultState("stone"));
  world.rawSetBlock({4, 64, 4}, defaultState("rail"));
  world.rawSetBlock({4, 65, 4}, defaultState("blue_ice"));
  auto cart = std::make_shared<MinecartHopper>(world, Vec3{4.5, 64.0625, 4.5});
  world.addEntity(cart);
  auto spawn = [&](Vec3 pos, int n) {
    auto item = std::make_shared<ItemEntity>(
        world, pos, itemStack("minecraft:gold_nugget", n), Vec3{});
    world.addEntity(item);
    return item;
  };
  auto beside = spawn({4.5, 64.2, 4.5}, 1);
  auto above = spawn({4.5, 66.0, 4.5}, 63);
  auto high = spawn({4.5, 66.2, 4.5}, 2);
  cart->tick(world);
  require(above->isRemoved() && !beside->isRemoved() && !high->isRemoved() &&
              cart->getContainerItem(0).count == 63,
          "cart prioritizes one stack through ice over local pickup");
  cart->tick(world);
  require(beside->isRemoved() && !high->isRemoved() &&
              cart->getContainerItem(0).count == 64,
          "cart picks up locally only after the upper intake misses");

  World recovery;
  recovery.loadChunk(0, 0);
  recovery.setSeed(12345);
  auto loaded = std::make_shared<MinecartHopper>(
      recovery, Vec3{4.49, 65.92, 4.99});
  loaded->setContainerItem(4, itemStack("minecraft:gold_nugget", 63));
  recovery.addEntity(loaded);
  loaded->hurt(recovery, DamageKind::Generic, 100.0f);
  int cargo = 0, carts = 0;
  for (std::size_t i = 0; auto *drop = itemAt(recovery, i); ++i) {
    if (drop->item.id() == "minecraft:hopper_minecart") {
      ++carts;
      require(close(drop->position.z, 4.99), "cart crosses return hopper edge");
    } else {
      require(drop->item.id() == "minecraft:gold_nugget" &&
                  drop->item.count > 0 && drop->item.count <= 30 &&
                  drop->boundingBox().maxZ <= 5.0 &&
                  drop->boundingBox().minZ >= 4.0,
              "cargo scatters in stacks inside its block");
      cargo += drop->item.count;
    }
  }
  require(loaded->isRemoved() && loaded->getContainerItem(4).empty() &&
              carts == 1 && cargo == 63,
          "destroying the cart preserves every nugget exactly once");
}

void minecartCauldronTiming() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({4, 64, 4}, defaultState("rail").with("waterlogged", "true"));
  world.rawSetBlock({4, 64, 5}, defaultState("lava_cauldron"));
  auto cart = std::make_shared<MinecartHopper>(
      world, Vec3{4.49000000953674, 65.921, 4.99000000953674});
  cart->deltaMovement = {0, -0.05605, 0};
  world.addEntity(cart);
  world.tick();
  require(cart->isRemoved(), "legacy cart takes both cauldron hits in one tick");
  auto *drop = itemAt(world);
  require(drop && drop->item.id() == "minecraft:hopper_minecart" &&
              !itemAt(world, 1) && close(drop->position.z, 4.99),
          "one hopper minecart drops at the recovery rail");
}

void railMovement() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 63, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({0, 64, 0},
                    defaultState("rail").with("shape", "north_south"));
  auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0625, 0.5});
  cart->deltaMovement = {0, 0, 0.2};
  world.addEntity(cart);
  world.tick();
  require(cart->onRails, "minecart detects rail below");
  require(cart->position.z > 0.5, "minecart moves along a north-south rail");
  require(close(cart->position.y, 64.0625, 1.0e-4),
          "minecart stays at rail height");
}
void poweredRail() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 63, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({0, 64, 0}, defaultState("powered_rail")
                                    .with("shape", "north_south")
                                    .with("powered", "true"));
  // A redstone conductor at the south end launches an idle cart north.
  world.rawSetBlock({0, 64, 1}, defaultState("smooth_stone"));
  auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0625, 0.5});
  world.addEntity(cart);
  world.tick();
  require(cart->deltaMovement.z < 0,
          "powered rail with a southern conductor accelerates north");
}
void poweredRailChain() {
  World world;
  for (int z = -1; z <= 1; ++z) {
    world.loadChunk(0, z);
    world.rawSetBlock({0, 63, z}, defaultState("smooth_stone"));
  }
  world.rawSetBlock({0, 64, -1}, defaultState("redstone_block"));
  world.rawSetBlock({0, 64, 0}, defaultState("powered_rail")
                                    .with("shape", "north_south")
                                    .with("powered", "true"));
  world.rawSetBlock({0, 64, 1}, defaultState("powered_rail")
                                    .with("shape", "north_south")
                                    .with("powered", "false"));
  world.neighborChanged({0, 64, 1}, "minecraft:redstone_block");
  require(world.getBlock({0, 64, 1}).get("powered") == "true",
          "powered rail chain propagates power up to eight blocks");
}
void ascendingRail() {
  World world;
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z) {
      world.loadChunk(x, z);
      world.rawSetBlock({x, 63, z}, defaultState("smooth_stone"));
    }
  world.rawSetBlock({1, 64, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({0, 64, 0},
                    defaultState("rail").with("shape", "ascending_east"));
  auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0625, 0.5});
  cart->deltaMovement = {0.2, 0, 0};
  world.addEntity(cart);
  world.tick();
  require(cart->position.x > 0.5, "minecart moves east on an ascending rail");
  require(cart->position.y > 64.5,
          "ascending-east rail lifts the minecart by one block");
}
void railBlockMetadata() {
  auto rail = defaultState("powered_rail");
  require(isRailBlock(rail), "powered rail is recognized");
  require(railShapeOf(rail) == RailShape::NorthSouth,
          "default rail shape is north-south");
  require(blockMetadata(rail).pushReaction == PushReaction::Normal &&
              !blockMetadata(rail).conductor,
          "rail metadata defaults");
  require(collisionShape(rail).empty(), "rails have no collision shape");
}
void detectorRail() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 63, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({0, 64, 0},
                    defaultState("detector_rail").with("shape", "north_south"));
  auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0625, 0.5});
  world.addEntity(cart);
  world.tick();
  require(world.getBlock({0, 64, 0}).get("powered") == "true",
          "detector rail powers when a minecart occupies it");
  require(world.getSignal({0, 64, 0}, Direction::Up) == 15,
          "powered detector rail emits 15");
  require(world.getSignal({0, 63, 0}, Direction::Down) == 15,
          "powered detector rail strongly powers the block below it");
  require(world.hasScheduledTick({0, 64, 0}, "minecraft:detector_rail"),
          "detector rail schedules its pressed recheck");
  world.removeEntity(world.entities.front());
  run(world, 20);
  require(world.getBlock({0, 64, 0}).get("powered") == "false",
          "detector rail releases when the minecart leaves");
}
void detectorRailComparatorUpdate() {
  World world = floorWorld();
  const Pos railPos{0, 64, 0};
  const Pos compPos{1, 64, 0};
  world.setBlock(railPos,
                 Blocks::DETECTOR_RAIL.defaultState().with("shape", "north_south"),
                 3);
  const BlockState comp = comparatorPlacementState(Direction::East);
  world.setBlock(compPos, comp, 3);
  diodeSetPlacedBy(world, compPos, comp);
  run(world, 3);
  require(world.comparatorOutput(compPos) == 0 &&
              world.getBlock(compPos).getView("powered") == "false",
          "comparator starts unpowered beside empty detector rail");

  auto cart = std::make_shared<MinecartChest>(world, Vec3{0.5, 64.0625, 0.5});
  cart->setContainerItem(0, itemStack("minecraft:stone", 64));
  world.addEntity(cart);
  // Tick 1: cart presses detector rail -> updateNeighbourForOutputSignal
  // schedules comparator; Tick 3: comparator updates its analog output.
  run(world, 4);
  require(world.getBlock(railPos).getView("powered") == "true",
          "detector rail powers with chest minecart");
  require(world.comparatorOutput(compPos) > 0 &&
              world.getBlock(compPos).getView("powered") == "true",
          "comparator updates via updateNeighbourForOutputSignal on cart enter");
  const int initialSignal = world.comparatorOutput(compPos);

  // Fill more slots while resting on the already-powered detector rail:
  // the 20-tick recheck still fires updateNeighbourForOutputSignal.
  for (int slot = 1; slot < 14; ++slot)
    cart->setContainerItem(slot, itemStack("minecraft:stone", 64));
  run(world, 24);
  require(world.comparatorOutput(compPos) > initialSignal,
          "comparator updates on 20-tick detector recheck when cart fill rises");

  // Removing the chest minecart drops detector rail & comparator back to 0.
  world.removeEntity(cart);
  run(world, 24);
  require(world.getBlock(railPos).getView("powered") == "false",
          "detector rail unpowers when chest minecart leaves");
  require(world.comparatorOutput(compPos) == 0 &&
              world.getBlock(compPos).getView("powered") == "false",
          "comparator clears via updateNeighbourForOutputSignal on cart leave");
}

void fallingBlockIntoFireAndReplaceables() {
  auto verifyReplaces = [](const BlockState &fallingBlock,
                           const BlockState &supportBelow,
                           const BlockState &occupant) {
    World world = floorWorld();
    world.rawSetBlock({0, 63, 0}, supportBelow);
    world.rawSetBlock({0, 64, 0}, occupant);
    world.setBlock({0, 65, 0}, fallingBlock, 3);
    run(world, 20);
    require(world.getBlock({0, 65, 0}).isAir(),
            "falling block leaves its starting cell");
    require(world.getBlock({0, 64, 0}).sameBlock(fallingBlock),
            "falling block falls into and replaces free block");
    require(world.entities.empty(), "landed falling block entity is discarded");
  };

  verifyReplaces(Blocks::SAND.defaultState(), Blocks::SMOOTH_STONE.defaultState(),
                 Blocks::FIRE.defaultState());
  verifyReplaces(Blocks::GRAVEL.defaultState(), Blocks::SOUL_SOIL.defaultState(),
                 Blocks::SOUL_FIRE.defaultState());
  verifyReplaces(Blocks::SAND.defaultState(), Blocks::GRASS_BLOCK.defaultState(),
                 Blocks::SHORT_GRASS.defaultState());

  // FallingBlockEntity falling from above passes through FIRE at y=65 without
  // landing on top of it, and lands at y=64 on solid floor.
  World world = floorWorld();
  world.rawSetBlock({0, 63, 0}, Blocks::SMOOTH_STONE.defaultState());
  world.rawSetBlock({0, 65, 0}, Blocks::FIRE.defaultState());
  FallingBlockEntity::fall(world, {0, 68, 0}, Blocks::SAND.defaultState());
  run(world, 30);
  require(world.getBlock({0, 64, 0}).is(Blocks::SAND),
          "falling block passes through FIRE and lands on floor below");
}

void explosionFireAndSourceAttribution() {
  // 1. Fire creation: fire=true spawns FIRE on solid-render blocks and
  //    SOUL_FIRE on soul_fire_base_blocks, never on GLASS (non-solid-render).
  {
    World world = floorWorld();
    for (int x = -5; x <= 5; ++x)
      for (int z = -5; z <= 5; ++z)
        world.rawSetBlock({x, 63, z}, defaultState("smooth_stone"));
    world.setSeed(777);
    world.rawSetBlock({1, 63, 1}, Blocks::GLASS.defaultState());
    world.rawSetBlock({-1, 63, 0}, Blocks::SOUL_SAND.defaultState());
    world.explode(nullptr, {0.5, 64.5, 0.5}, 4.0f, true);
    int fireCount = 0;
    for (int x = -6; x <= 6; ++x)
      for (int y = 58; y <= 70; ++y)
        for (int z = -6; z <= 6; ++z) {
          const BlockState st = world.getBlock({x, y, z});
          if (st.is(Blocks::FIRE) || st.is(Blocks::SOUL_FIRE))
            ++fireCount;
        }
    require(fireCount > 0, "explosion with fire=true creates fire blocks");
    require(!world.getBlock({1, 64, 1}).is(Blocks::FIRE),
            "explosion fire is not placed on non-solid-render glass");
  }

  // 2. Source damage attribution: PrimedTnt with owner attributes directEntity
  //    to PrimedTnt and causingEntity to owner; LivingEntity attributes both to
  //    itself.
  {
    struct RecordingMob final : public LivingEntity {
      RecordingMob() : LivingEntity("minecraft:zombie") {}
      std::optional<DamageSource> lastSource;
      bool hurtServer(World &world, const DamageSource &source,
                      float amount) override {
        lastSource = source;
        return LivingEntity::hurtServer(world, source, amount);
      }
    };

    World world = floorWorld();
    auto player = std::make_shared<ServerPlayer>(world, Vec3{10.0, 64.0, 10.0},
                                                 "Bomber");
    world.addEntity(player);
    auto target = std::make_shared<RecordingMob>();
    target->setPos({1.5, 64.0, 0.5});
    world.addEntity(target);

    auto tnt = std::make_shared<PrimedTnt>(world, Vec3{0.5, 64.0, 0.5});
    tnt->fuse = 1;
    tnt->setOwner(player.get());
    world.addEntity(tnt);
    run(world, 1);

    require(target->lastSource.has_value(),
            "TNT explosion invokes hurtServer with DamageSource");
    require(target->lastSource->kind == DamageKind::Explosion &&
                target->lastSource->isExplosion,
            "TNT explosion DamageSource has Explosion kind/flag");
    require(target->lastSource->directEntity == tnt.get(),
            "TNT explosion directEntity is the PrimedTnt");
    require(target->lastSource->causingEntity == player.get(),
            "TNT explosion causingEntity is the TNT owner");

    auto creeper = std::make_shared<RecordingMob>();
    creeper->setPos({-5.0, 64.0, -5.0});
    world.addEntity(creeper);
    auto victim2 = std::make_shared<RecordingMob>();
    victim2->setPos({-4.0, 64.0, -5.0});
    world.addEntity(victim2);
    world.explode(creeper.get(), {-5.0, 64.0, -5.0}, 3.0f, false);
    require(victim2->lastSource.has_value() &&
                victim2->lastSource->directEntity == creeper.get() &&
                victim2->lastSource->causingEntity == creeper.get(),
            "LivingEntity explosion source sets directEntity and causingEntity");
  }
}

void railSupport() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 63, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({0, 64, 0},
                    defaultState("rail").with("shape", "north_south"));
  world.setBlock({0, 63, 0}, defaultState("air"));
  require(isAirState(world.getBlock({0, 64, 0})),
          "unsupported rail is removed");
  ItemEntity *drop = itemAt(world);
  require(drop && drop->item.id() == "minecraft:rail",
          "unsupported rail drops its item entity");
}
void railCurve() {
  World world;
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z) {
      world.loadChunk(x, z);
      world.rawSetBlock({x, 63, z}, defaultState("smooth_stone"));
    }
  // A corner made from independently placed rails must curve rather than stay
  // straight: the west/east and north/south groups each have one connection.
  world.setBlock({0, 64, 0}, defaultState("rail"));
  world.setBlock({1, 64, 0}, defaultState("rail"));
  world.setBlock({0, 64, 1}, defaultState("rail"));
  require(world.getBlock({0, 64, 0}).get("shape") != "north_south" ||
              world.getBlock({0, 64, 1}).get("shape") != "north_south" ||
              world.getBlock({1, 64, 0}).get("shape") != "north_south",
          "rail placement reorients at least one connected rail");
}
void railPistonSupport() {
  World world;
  world.loadChunk(0, 0);
  auto rail = defaultState("rail");
  world.rawSetBlock(
      {0, 63, 0},
      defaultState("piston").with("facing", "down").with("extended", "true"));
  require(railCanSurvive(world, {0, 64, 0}, rail),
          "downward extended piston base supports a rail on its full top");
  world.rawSetBlock({0, 63, 0},
                    defaultState("piston_head").with("facing", "up"));
  require(railCanSurvive(world, {0, 64, 0}, rail),
          "upward piston head's full top supports a rail");
  for (auto state :
       {defaultState("piston").with("facing", "up").with("extended", "true"),
        defaultState("cobblestone_wall"), defaultState("honey_block"),
        defaultState("white_carpet")}) {
    world.rawSetBlock({0, 63, 0}, state);
    require(!railCanSurvive(world, {0, 64, 0}, rail),
            "rail support needs the top outer ring at block height");
  }
}
void railJunctionPowerSwitch() {
  auto world = floorWorld();
  for (Pos pos : {Pos{0, 64, 0}, Pos{0, 64, -1}, Pos{0, 64, 1}})
    world.rawSetBlock(pos, defaultState("rail"));
  world.rawSetBlock({1, 64, 0},
                    defaultState("rail").with("shape", "east_west"));
  world.neighborChanged({0, 64, 0}, "minecraft:redstone_block");
  require(world.getBlock({0, 64, 0}).get("shape") == "south_east",
          "unpowered T junction prefers the south-east turn");
  world.setBlock({0, 63, 0}, defaultState("redstone_block"));
  world.neighborChanged({0, 64, 0}, "minecraft:redstone_block");
  require(world.getBlock({0, 64, 0}).get("shape") == "north_east",
          "power switches the T junction to the north-east turn");
  world.setBlock({0, 63, 0}, defaultState("smooth_stone"));
  // RailBlock only re-evaluates a junction for a signal-source notification;
  // Level uses the removed block as the source when power is taken away.
  world.neighborChanged({0, 64, 0}, "minecraft:redstone_block");
  require(world.getBlock({0, 64, 0}).get("shape") == "south_east",
          "removing power switches the T junction back");
}
class ProbeEntity : public Entity {
public:
  ProbeEntity(World &, std::vector<int> &order, int value,
              std::shared_ptr<Entity> spawn = nullptr)
      : Entity("minecraft:item"), order_(order), value_(value),
        spawn_(std::move(spawn)) {
    setPos(0.5, 64.0, 0.5);
  }
  void tick(World &world) override {
    order_.push_back(value_);
    if (spawn_) {
      auto next = spawn_;
      spawn_.reset();
      world.addEntity(next);
    }
  }

private:
  std::vector<int> &order_;
  int value_;
  std::shared_ptr<Entity> spawn_;
};
class RemovingProbe : public Entity {
public:
  RemovingProbe(std::vector<int> &order, std::shared_ptr<Entity> target)
      : Entity("minecraft:item"), order_(order), target_(std::move(target)) {
    setPos(0.5, 64.0, 0.5);
  }
  void tick(World &world) override {
    order_.push_back(10);
    world.removeEntity(target_);
    discard();
  }
private:
  std::vector<int> &order_;
  std::shared_ptr<Entity> target_;
};
void entityTickOrder() {
  auto world = floorWorld();
  std::vector<int> order;
  world.addEntity(std::make_shared<ProbeEntity>(world, order, 1));
  world.addEntity(std::make_shared<ProbeEntity>(world, order, 2));
  world.tick();
  require((order == std::vector<int>{1, 2}),
          "entities tick in registration order");
  order.clear();
  auto late = std::make_shared<ProbeEntity>(world, order, 3);
  world.addEntity(std::make_shared<ProbeEntity>(world, order, 4, late));
  world.tick();
  require((order == std::vector<int>{1, 2, 4}),
          "entity added during the pass waits for the next pass");
  order.clear();
  world.tick();
  require(std::find(order.begin(), order.end(), 3) != order.end(),
          "deferred entity ticks on the following pass");

  auto removals = floorWorld();
  order.clear();
  auto skipped = std::make_shared<ProbeEntity>(removals, order, 11);
  auto first = std::make_shared<ProbeEntity>(removals, order, 9);
  auto last = std::make_shared<ProbeEntity>(removals, order, 12);
  removals.addEntity(first);
  removals.addEntity(std::make_shared<RemovingProbe>(order, skipped));
  removals.addEntity(skipped);
  removals.addEntity(last);
  removals.tick();
  require((order == std::vector<int>{9, 10, 12}),
          "discarded entity is skipped during the current snapshot");
  require(removals.entities.size() == 2 && removals.entities[0] == first &&
              removals.entities[1] == last,
          "entity cleanup retains survivors in registration order");
}
void persistentUuidGeneratorIsRestartIndependent() {
  World first;
  World second;
  first.setSeed(2614786);
  second.setSeed(2614786);
  first.loadChunk(0, 0);
  second.loadChunk(0, 0);
  auto firstEntity = std::make_shared<ItemEntity>(
      first, Vec3{.5, 64.0, .5}, itemStack("minecraft:stone", 3), Vec3{});
  auto secondEntity = std::make_shared<ItemEntity>(
      second, Vec3{.5, 64.0, .5}, itemStack("minecraft:stone", 3), Vec3{});
  first.addEntity(firstEntity);
  second.addEntity(secondEntity);
  require(firstEntity->id == secondEntity->id,
          "restart fixture reuses runtime id 1");
  require(firstEntity->uuid != secondEntity->uuid &&
              firstEntity->uuid != std::array<std::int32_t, 4>{} &&
              secondEntity->uuid != std::array<std::int32_t, 4>{},
          "same seed/runtime id instances do not reuse persistent UUIDs");
  auto thirdEntity = std::make_shared<ItemEntity>(
      first, Vec3{1.5, 64.0, 1.5}, itemStack("minecraft:stone", 1), Vec3{});
  first.addEntity(thirdEntity);
  require(thirdEntity->uuid != firstEntity->uuid,
          "one process allocates distinct persistent UUIDs");
  std::cout << "persistent_uuid same_seed_same_runtime_id=distinct\n";
}

void entityHeightBoundaries() {
  World world;
  world.loadChunk(0, 0);
  auto upper = std::make_shared<ItemEntity>(world, Vec3{.5, 320.5, .5},
                                            itemStack("white_carpet"), Vec3{});
  auto lower = std::make_shared<ItemEntity>(world, Vec3{.5, -64.5, .5},
                                            itemStack("white_carpet"), Vec3{});
  auto voidItem = std::make_shared<ItemEntity>(
      world, Vec3{.5, -129, .5}, itemStack("white_carpet"), Vec3{});
  auto unloaded = std::make_shared<ItemEntity>(
      world, Vec3{16.5, -64.5, .5}, itemStack("white_carpet"), Vec3{});
  world.addEntity(upper);
  world.addEntity(lower);
  world.addEntity(voidItem);
  world.addEntity(unloaded);
  world.tick();
  require(upper->tickCount == 1 && upper->position.y < 320.5,
          "items above build height still fall in an entity-ticking chunk");
  require(lower->tickCount == 1 && lower->position.y < -64.5,
          "items below build height must not freeze before reaching the void");
  require(voidItem->isRemoved(), "void removal executes below minY minus 64");
  require(unloaded->tickCount == 0, "unloaded X/Z chunk still pauses entities");
  run(world, 120);
  require(lower->isRemoved(),
          "a falling item eventually crosses the void threshold");
  // PrimedTnt.tick intentionally doesn't call Entity.baseTick in vanilla:
  // TNT below the void threshold keeps counting down instead of void-killing.
  world.rules.tntExplodes = false;
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{.5, -129, .5});
  tnt->fuse = 2;
  world.addEntity(tnt);
  world.tick();
  require(!tnt->isRemoved() && tnt->fuse == 1,
          "TNT preserves its separate void behavior and continues its fuse");
  world.tick();
  require(tnt->isRemoved(), "TNT still expires at zero fuse");
  auto falling = std::make_shared<FallingBlockEntity>(
      world, Vec3{.5, 320, .5}, defaultState("smooth_stone"));
  falling->time = 100;
  falling->deltaMovement.y = .04;
  world.addEntity(falling);
  world.tick();
  require(falling->isRemoved(), "falling block timeout uses inclusive vanilla "
                                "maxY (319), not exclusive C++ maxY (320)");
}
void storageEntityImport() {
  LoadedWorld loaded;
  loaded.chunks = {{0, 0}};
  nbt::Tag pos = nbt::Tag::makeList(6);
  for (double value : {0.5, 64.0, 0.5}) {
    pos.asList().push_back(nbt::Tag::makeDouble(value));
  }
  nbt::Tag entity = nbt::Tag::makeCompound();
  entity.put("id", nbt::Tag::makeString("minecraft:item"));
  entity.put("Pos", std::move(pos));
  nbt::Tag item = nbt::Tag::makeCompound();
  item.put("id", nbt::Tag::makeString("minecraft:white_carpet"));
  item.put("count", nbt::Tag::makeInt(3));
  entity.put("Item", std::move(item));
  loaded.entities.push_back(entity);
  World world;
  importWorld(loaded, world);
  auto *itemEntity = itemAt(world);
  require(itemEntity && itemEntity->item.count == 3 &&
              itemEntity->item.id() == "minecraft:white_carpet",
          "item entity NBT is imported");
}

// Slab test used by the reference scan: does the segment touch this world-space
// box? Independent of World::clip's traversal, only of its per-box answer.
bool rayHits(double x0, double y0, double z0, double x1, double y1, double z1,
             Vec3 from, Vec3 to) {
  double tmin = 0, tmax = 1;
  const double lo[3] = {x0, y0, z0};
  const double hi[3] = {x1, y1, z1};
  const double start[3] = {from.x, from.y, from.z};
  const double delta[3] = {to.x - from.x, to.y - from.y, to.z - from.z};
  for (int axis = 0; axis < 3; ++axis) {
    if (std::abs(delta[axis]) < 1.0e-7) {
      if (start[axis] < lo[axis] || start[axis] > hi[axis])
        return false;
      continue;
    }
    double a = (lo[axis] - start[axis]) / delta[axis];
    double b = (hi[axis] - start[axis]) / delta[axis];
    if (a > b)
      std::swap(a, b);
    tmin = std::max(tmin, a);
    tmax = std::min(tmax, b);
    if (tmin > tmax)
      return false;
  }
  return true;
}

// Every block in the segment's bounding box, no traversal shortcut: the answer
// World::clip must keep producing after switching to BlockGetter.traverseBlocks'
// DDA.
bool scanClip(World &world, Vec3 from, Vec3 to) {
  const int x0 = static_cast<int>(std::floor(std::min(from.x, to.x)));
  const int y0 = static_cast<int>(std::floor(std::min(from.y, to.y)));
  const int z0 = static_cast<int>(std::floor(std::min(from.z, to.z)));
  const int x1 = static_cast<int>(std::floor(std::max(from.x, to.x)));
  const int y1 = static_cast<int>(std::floor(std::max(from.y, to.y)));
  const int z1 = static_cast<int>(std::floor(std::max(from.z, to.z)));
  for (int x = x0; x <= x1; ++x)
    for (int y = y0; y <= y1; ++y)
      for (int z = z0; z <= z1; ++z) {
        const Pos pos{x, y, z};
        const auto state = world.getBlock(pos);
        if (state.isAir())
          continue;
        VoxelShape moving;
        const VoxelShape &shape =
            state.is(Blocks::MOVING_PISTON)
                ? (moving = collisionShape(world, pos, state), moving)
                : collisionShape(state);
        for (const auto &b : shape)
          if (rayHits(b.x0 / 16.0 + x, b.y0 / 16.0 + y, b.z0 / 16.0 + z,
                      b.x1 / 16.0 + x, b.y1 / 16.0 + y, b.z1 / 16.0 + z,
                      from, to))
            return true;
      }
  return false;
}

void clipTraversal() {
  World world;
  for (int x = -1; x <= 1; ++x)
    for (int z = -1; z <= 1; ++z)
      world.loadChunk(x, z);
  for (int x = -12; x <= 12; ++x)
    for (int z = -12; z <= 12; ++z)
      world.rawSetBlock({x, 62, z}, defaultState("smooth_stone"));
  // Full wall at x=4, a 0.0625-high carpet, a partial snow layer and a glass
  // cube, so the ray meets full, thin and airborne-only cells.
  for (int y = 63; y <= 66; ++y)
    for (int z = -6; z <= 6; ++z)
      world.rawSetBlock({4, y, z}, defaultState("smooth_stone"));
  world.rawSetBlock({-3, 63, 2}, defaultState("white_carpet"));
  world.rawSetBlock({-6, 63, -4}, defaultState("snow"));
  world.rawSetBlock({0, 65, 0}, defaultState("glass"));

  // Axis-aligned cases with a known answer.
  require(world.clip({2.5, 64.5, 0.5}, {6.5, 64.5, 0.5}),
          "clip crosses a one-block wall");
  require(!world.clip({2.5, 64.5, 8.5}, {6.5, 64.5, 8.5}),
          "clip misses the wall outside its extent");
  // BlockGetter.traverseBlocks pushes both endpoints outward by 1e-7, so a
  // segment that ends exactly on the wall face still enters the wall cell (the
  // exhaustive scan answers the same way for the same endpoint).
  require(world.clip({2.5, 64.5, 0.5}, {4.0, 64.5, 0.5}),
          "clip visits the cell of a boundary endpoint");
  require(!world.clip({2.5, 64.5, 0.5}, {3.9999, 64.5, 0.5}),
          "clip does not reach the wall before the face");
  require(world.clip({-5.5, 63.03125, 2.5}, {-1.5, 63.03125, 2.5}),
          "clip hits a 1/16-high carpet");
  require(!world.clip({-5.5, 63.5, 2.5}, {-1.5, 63.5, 2.5}),
          "clip passes over a 1/16-high carpet");
  require(world.clip({0.2, 65.2, 0.2}, {0.8, 65.8, 0.8}),
          "clip probes the block that contains the start point");
  require(!world.clip({-0.5, 70.5, -0.5}, {6.5, 74.5, 6.5}),
          "clip through open air reports no hit");

  // Random short segments must agree with the exhaustive bounding-box scan.
  std::uint64_t state = 0x9E3779B97F4A7C15ull;
  const auto nextDouble = [&state](double lo, double hi) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    const double unit = static_cast<double>((state >> 11) & ((1ull << 53) - 1)) /
                        static_cast<double>(1ull << 53);
    return lo + (hi - lo) * unit;
  };
  int hits = 0;
  for (int i = 0; i < 20000; ++i) {
    const Vec3 from{nextDouble(-10.5, 10.5), nextDouble(62.0, 68.0),
                    nextDouble(-10.5, 10.5)};
    const Vec3 to{from.x + nextDouble(-5.5, 5.5), from.y + nextDouble(-3.5, 3.5),
                  from.z + nextDouble(-5.5, 5.5)};
    const bool expected = scanClip(world, from, to);
    const bool actual = world.clip(from, to);
    hits += actual ? 1 : 0;
    require(actual == expected,
            "clip agrees with the exhaustive segment scan");
  }
  require(hits > 2000 && hits < 18000,
          "clip fixture produces a mix of hits and misses");
}

void noGravityPhysicsEntities() {
  World world;
  world.loadChunk(0, 0);
  auto item = std::make_shared<ItemEntity>(
      world, Vec3{2.5, 70.0, 2.5}, itemStack("minecraft:stone", 1), Vec3{0, 0, 0});
  item->setNoGravity(true);
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{4.5, 70.0, 2.5}, Vec3{0, 0, 0});
  tnt->setNoGravity(true);
  tnt->fuse = 40;
  auto falling = std::make_shared<FallingBlockEntity>(
      world, Vec3{6.5, 70.0, 2.5}, defaultState("sand"));
  falling->setNoGravity(true);
  falling->setDeltaMovement(0, 0, 0);
  auto orb = std::make_shared<ExperienceOrb>(world, Vec3{8.5, 70.0, 2.5}, 5);
  orb->setNoGravity(true);
  orb->setDeltaMovement(0, 0, 0);

  world.addEntity(item);
  world.addEntity(tnt);
  world.addEntity(falling);
  world.addEntity(orb);
  run(world, 5);

  require(close(item->position.y, 70.0) && close(item->deltaMovement.y, 0.0),
          "NoGravity ItemEntity does not accelerate downward");
  require(close(tnt->position.y, 70.0) && close(tnt->deltaMovement.y, 0.0),
          "NoGravity PrimedTnt does not accelerate downward");
  require(close(falling->position.y, 70.0) && close(falling->deltaMovement.y, 0.0),
          "NoGravity FallingBlockEntity does not accelerate downward");
  require(close(orb->position.y, 70.0) && close(orb->deltaMovement.y, 0.0),
          "NoGravity ExperienceOrb does not accelerate downward");

  // Disabling NoGravity restores normal downward acceleration.
  item->setNoGravity(false);
  tnt->setNoGravity(false);
  falling->setNoGravity(false);
  orb->setNoGravity(false);
  world.tick();
  require(item->position.y < 70.0 && tnt->position.y < 70.0 &&
              falling->position.y < 70.0 && orb->position.y < 70.0,
          "clearing NoGravity resumes normal gravity");
}

void itemMergeCandidateOrder(bool dense) {
  auto drop = [dense](World &world, ItemStack stack) {
    if (dense && world.entities.empty()) {
      for (int i = 0; i < 70; ++i)
        world.addEntity(std::make_shared<ItemEntity>(
            world, Vec3{2.5, 64, 0.5}, ItemStack(Items::STONE, 63), Vec3{}));
    }
    auto e = std::make_shared<ItemEntity>(
        world, Vec3{0.5, 64, 0.5}, std::move(stack), Vec3{});
    e->pickupDelay = 0;
    world.addEntity(e);
    return e;
  };
  auto stone = [](int count, int limit) {
    ItemComponentData data;
    data.set<ComponentId::MaxStackSize>(limit);
    return withItemComponents(ItemStack(Items::STONE, count), data);
  };

  // Tick only the initiating item at a 40-tick boundary. Candidates must
  // not get their own merge pass and mask a wrong survivor or stale count.
  {
    auto w = floorWorld();
    auto a = drop(w, ItemStack(Items::STONE, 30));
    auto b = drop(w, ItemStack(Items::STONE, 20));
    auto c = drop(w, ItemStack(Items::STONE, 20));
    a->tickCount = 39;
    a->age = 88;
    b->age = 17;
    a->pickupDelay = 3;
    b->pickupDelay = 7;
    w.tick();
    require(!a->isRemoved() && b->isRemoved() && !c->isRemoved() &&
                a->item.count == 50 && c->item.count == 20 &&
                a->age == 18 && a->pickupDelay == 7,
            "30+20 fills the first stack too far to accept the next 20");
  }
  {
    auto w = floorWorld();
    auto a = drop(w, ItemStack(Items::STONE, 40));
    auto b = drop(w, ItemStack(Items::STONE, 40));
    auto c = drop(w, ItemStack(Items::DIRT, 1));
    ItemComponentData patch;
    patch.set<ComponentId::RepairCost>(1);
    auto d = drop(w, withItemComponents(ItemStack(Items::STONE, 1), patch));
    auto e = drop(w, ItemStack(Items::STONE, 1));
    auto f = drop(w, ItemStack(Items::STONE, 1));
    e->pickupDelay = 32767;
    f->age = -32768;
    auto exact = drop(w, ItemStack(Items::STONE, 24));
    a->tickCount = 39;
    w.tick();
    require(a->item.count == 64 && b->item.count == 40 &&
                !c->isRemoved() && !d->isRemoved() && !e->isRemoved() &&
                !f->isRemoved() && exact->isRemoved(),
            "skip overflow, other IDs, components and ineligible candidates");
  }
  {
    auto w = floorWorld();
    auto a = drop(w, ItemStack(Items::STONE, 3));
    auto b = drop(w, ItemStack(Items::STONE, 3));
    auto c = drop(w, ItemStack(Items::STONE, 2));
    a->tickCount = 39;
    w.tick();
    require(a->isRemoved() && !b->isRemoved() && b->item.count == 6 &&
                !c->isRemoved() && c->item.count == 2,
            "equal counts keep the neighbour and stop the removed initiator");
  }
  {
    auto w = floorWorld();
    auto a = drop(w, stone(30, 99));
    auto b = drop(w, stone(40, 99));
    auto c = drop(w, stone(5, 99));
    a->tickCount = 39;
    w.tick();
    require(!a->isRemoved() && a->item.count == 11 &&
                b->item.count == 64 && !b->isRemoved() && c->isRemoved(),
            "partial transfer leaves 6 on the initiator before the next pair");
  }
  {
    auto w = floorWorld();
    auto a = drop(w, stone(9, 16));
    auto b = drop(w, stone(8, 16));
    auto c = drop(w, stone(7, 16));
    a->tickCount = 39;
    w.tick();
    require(a->item.count == 16 && b->item.count == 8 && c->isRemoved(),
            "respect a low custom limit and distinct but equal components");
  }
}

void itemMergeIndexControl() {
  struct Probe : ItemEntity {
    using ItemEntity::ItemEntity;
    int candidates = 0;
  };
  auto w = floorWorld();
  const Vec3 pos{0.5, 64, 0.5};
  auto source = std::make_shared<Probe>(w, pos, ItemStack(Items::STONE, 63), Vec3{});
  w.addEntity(source);
  std::shared_ptr<ItemEntity> last;
  for (int i = 0; i < 11; ++i) {
    last = std::make_shared<ItemEntity>(w, pos, ItemStack(Items::STONE, 63), Vec3{});
    w.addEntity(last);
  }
  auto count = [&] {
    source->candidates = 0;
    w.entitySectionManager().visitItemMergeCandidates(
        *source, source->boundingBox().inflate(0.5, 0.0, 0.5),
        [](ItemEntity &self, ItemEntity &, World &) {
          ++static_cast<Probe &>(self).candidates;
          return true;
        });
    return source->candidates;
  };
  require(count() == (TUFF_OPT_ITEM_MERGE_INDEX ? 0 : 11),
          "only the indexed build skips all the large neighbours");
  last->item.count = 1;
  last->syncDataFields();
  require(count() == (TUFF_OPT_ITEM_MERGE_INDEX ? 1 : 11),
          "a small neighbour must become visible immediately");
}

void itemMergeSectionIndex() {
  auto drop = [](World &world, int count, double x = 0.5) {
    auto e = std::make_shared<ItemEntity>(
        world, Vec3{x, 64, 0.5}, ItemStack(Items::STONE, count), Vec3{});
    world.addEntity(e);
    return e;
  };
  auto merge = [](World &world, ItemEntity &source) {
    source.tickCount = 39;
    world.tick();
  };
  {
    auto w = floorWorld();
    // Build a dense section, then shrink a previously ineligible neighbour
    // through a real partial minecart pickup. No intervening world tick.
    auto b = drop(w, 63);
    auto a = drop(w, 40);
    for (int i = 0; i < 12; ++i)
      drop(w, 63, 2.5);
    merge(w, *a);
    require(a->item.count == 40 && b->item.count == 63,
            "two large piles must not merge");
    MinecartHopper cart(w, Vec3{0.5, 64.0625, 0.5});
    for (int i = 0; i < 5; ++i)
      cart.setContainerItem(i, ItemStack(Items::STONE, i ? 64 : 25));
    cart.tick(w);
    require(b->item.count == 24 && cart.getContainerItem(0).count == 64,
            "cart takes exactly 39, leaving a small candidate");
    merge(w, *a);
    require(a->item.count == 64 && b->isRemoved(),
            "partial cart pickup updates the half-full group immediately");
  }
  {
    auto w = floorWorld();
    std::vector<std::shared_ptr<ItemEntity>> filler;
    for (int i = 0; i < 100; ++i)
      filler.push_back(drop(w, 63));
    auto a = drop(w, 63);
    auto b = drop(w, 63);
    merge(w, *a);
    b->item = ItemStack(Items::DIRT, 1);
    b->syncDataFields();
    merge(w, *a);
    require(!b->isRemoved(), "different item type stays separate");
    for (int i = 0; i < 70; ++i)
      filler[i]->discard();
    merge(w, *a);
    b->item = ItemStack(Items::STONE, 1);
    b->syncDataFields();
    b->setPos(Vec3{2.5, 64, 0.5});
    merge(w, *a);
    require(!b->isRemoved(), "indexed slots still check current bounds");
    b->setPos(Vec3{0.5, 64, 0.5});
    merge(w, *a);
    require(b->isRemoved() && a->item.count == 64,
            "slot compaction and item replacement preserve merge eligibility");
    auto c = drop(w, 1, -0.5);
    c->setPos(Vec3{0.5, 64, 0.5});
    merge(w, *filler.back());
    require(c->isRemoved() && filler.back()->item.count == 64,
            "arrival from a different section enters the existing index");
  }
  {
    auto w = floorWorld();
    ItemComponentData data;
    data.set<ComponentId::MaxStackSize>(98);
    auto custom = [&](int n) {
      auto e = drop(w, n);
      e->item = withItemComponents(e->item, data);
      e->syncDataFields();
      return e;
    };
    auto a = custom(49);
    auto b = custom(49);
    auto c = custom(60);
    for (int i = 0; i < 12; ++i)
      drop(w, 63);
    merge(w, *a);
    require(a->item.count == 30 && b->item.count == 64 && c->item.count == 64,
            "a partial 49+49 transfer enables a later 60 in the same word");
  }
}

void itemMergeOwnerBoundaryAndResistance() {
  // 1) Owner boundary on item merging (ItemEntity.java:224-233).
  auto world = floorWorld();
  const EntityUuid ownerA{1, 2, 3, 4};
  const EntityUuid ownerB{5, 6, 7, 8};
  auto pubItem = std::make_shared<ItemEntity>(
      world, Vec3{0.5, 64.0, 0.5}, itemStack("minecraft:stone", 2), Vec3{0, 0, 0});
  auto ownedA1 = std::make_shared<ItemEntity>(
      world, Vec3{0.6, 64.0, 0.5}, itemStack("minecraft:stone", 2), Vec3{0, 0, 0});
  ownedA1->setTarget(ownerA);
  auto ownedB = std::make_shared<ItemEntity>(
      world, Vec3{0.7, 64.0, 0.5}, itemStack("minecraft:stone", 2), Vec3{0, 0, 0});
  ownedB->setTarget(ownerB);
  pubItem->pickupDelay = ownedA1->pickupDelay = ownedB->pickupDelay = 0;
  world.addEntity(pubItem);
  world.addEntity(ownedA1);
  world.addEntity(ownedB);
  run(world, 40);
  require(!pubItem->isRemoved() && !ownedA1->isRemoved() && !ownedB->isRemoved(),
          "items with distinct owners (or public vs owned) do not merge");

  auto ownedA2 = std::make_shared<ItemEntity>(
      world, Vec3{0.62, 64.0, 0.5}, itemStack("minecraft:stone", 3), Vec3{0, 0, 0});
  ownedA2->setTarget(ownerA);
  ownedA2->pickupDelay = 0;
  world.addEntity(ownedA2);
  run(world, 40);
  const int totalA = (ownedA1->isRemoved() ? 0 : ownedA1->item.count) +
                     (ownedA2->isRemoved() ? 0 : ownedA2->item.count);
  require((ownedA1->isRemoved() != ownedA2->isRemoved()) && totalA == 5,
          "items with identical owner merge cleanly");

  // 2) Damage resistance & invulnerability & mobGriefing (ItemEntity.java:279-297).
  auto dmgWorld = floorWorld();
  auto star = std::make_shared<ItemEntity>(
      dmgWorld, Vec3{1.0, 64.0, 0.5}, itemStack("minecraft:nether_star", 1),
      Vec3{0, 0, 0});
  dmgWorld.addEntity(star);
  auto tnt = std::make_shared<PrimedTnt>(dmgWorld, Vec3{0.5, 64.0, 0.5}, Vec3{0, 0, 0});
  tnt->fuse = 1;
  dmgWorld.addEntity(tnt);
  dmgWorld.tick();
  require(!star->isRemoved() && star->health == 5,
          "Nether Star ItemEntity is immune to TNT explosions");

  auto invulnItem = std::make_shared<ItemEntity>(
      dmgWorld, Vec3{2.0, 64.0, 0.5}, itemStack("minecraft:stone", 1), Vec3{0, 0, 0});
  invulnItem->setInvulnerable(true);
  require(!invulnItem->hurt(dmgWorld, DamageKind::Explosion, 10.0f) &&
              !invulnItem->isRemoved(),
          "invulnerable ItemEntity resists normal damage");
  require(invulnItem->hurt(dmgWorld, DamageKind::GenericKill, 10.0f) &&
              invulnItem->isRemoved(),
          "GenericKill bypasses ItemEntity invulnerability");

  auto fireResItem = std::make_shared<ItemEntity>(
      dmgWorld, Vec3{2.0, 64.0, 0.5}, itemStack("minecraft:netherite_ingot", 1),
      Vec3{0, 0, 0});
  require(!fireResItem->hurt(dmgWorld, DamageKind::Fire, 5.0f) &&
              !fireResItem->hurt(dmgWorld, DamageKind::Lava, 5.0f) &&
              !fireResItem->isRemoved(),
          "fire-resistant item resists fire and lava");
  require(fireResItem->hurt(dmgWorld, DamageKind::Explosion, 5.0f) &&
              fireResItem->isRemoved(),
          "fire-resistant item is still damaged by explosions");

  auto mobVictim = std::make_shared<ItemEntity>(
      dmgWorld, Vec3{2.0, 64.0, 0.5}, itemStack("minecraft:stone", 1), Vec3{0, 0, 0});
  auto zombie = createMob(dmgWorld, "minecraft:zombie");
  require(zombie != nullptr, "zombie created for mobGriefing test");
  const DamageSource mobExplosion =
      DamageSource::fromKind(DamageKind::Explosion, zombie.get(), zombie.get());
  dmgWorld.rules.mobGriefing = false;
  require(!mobVictim->hurtServer(dmgWorld, mobExplosion, 10.0f) &&
              !mobVictim->isRemoved(),
          "mob-caused item damage respects mobGriefing=false");
  dmgWorld.rules.mobGriefing = true;
  require(mobVictim->hurtServer(dmgWorld, mobExplosion, 10.0f) &&
              mobVictim->isRemoved(),
          "mob-caused item damage applies when mobGriefing=true");
}

void primedTntFluidInteractionAndOwnerRoundTrip() {
  // 1) Flowing water pushes PrimedTnt while fuse > 0 (PrimedTnt.java:108-119).
  auto world = floorWorld();
  for (int x = -1; x <= 4; ++x) {
    world.rawSetBlock({x, 63, 0}, defaultState("smooth_stone"));
    world.rawSetBlock({x, 64, -1}, defaultState("smooth_stone"));
    world.rawSetBlock({x, 64, 1}, defaultState("smooth_stone"));
  }
  world.rawSetBlock({-1, 64, 0}, defaultState("smooth_stone"));
  world.rawSetBlock({0, 64, 0}, defaultState("water").with("level", "0"));
  world.rawSetBlock({1, 64, 0}, defaultState("water").with("level", "1"));
  world.rawSetBlock({2, 64, 0}, defaultState("water").with("level", "2"));
  world.rawSetBlock({3, 64, 0}, defaultState("water").with("level", "3"));

  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{1.5, 64.0, 0.5}, Vec3{0, 0, 0});
  tnt->fuse = 20;
  world.addEntity(tnt);
  run(world, 10);
  require(!tnt->isRemoved() && tnt->position.x > 1.55,
          "PrimedTnt updates fluid interaction and is pushed by flowing water");

  // 2) PrimedTnt owner UUID persistence via general NBT codec & chunk codec.
  World nbtWorld;
  nbtWorld.loadChunk(0, 0);
  auto ownerMob = createMob(nbtWorld, "minecraft:zombie");
  ownerMob->setPos(2.5, 64.0, 2.5);
  ownerMob->uuid = {11, 22, 33, 44};
  nbtWorld.addEntity(ownerMob);

  auto ownedTnt = std::make_shared<PrimedTnt>(
      nbtWorld, Vec3{3.5, 64.0, 3.5}, Vec3{0, 0, 0});
  ownedTnt->uuid = {55, 66, 77, 88};
  ownedTnt->fuse = 35;
  ownedTnt->setOwner(ownerMob.get());
  std::string err;
  nbt::Tag tag = entity_codec::encodeEntityNbt(*ownedTnt, err);
  require(!tag.isEnd() && err.empty(), "PrimedTnt encodes with owner");
  require(tag.get("owner") != nullptr && tag.get("owner")->isIntArray() &&
              tag.get("owner")->asInts().size() == 4,
          "PrimedTnt NBT writes owner IntArray[4]");
  const auto decoded = entity_codec::decodeEntityNbt(nbtWorld, tag);
  require(decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity,
          "PrimedTnt decodes with owner");
  auto *restoredTnt = dynamic_cast<PrimedTnt *>(decoded.entity.get());
  require(restoredTnt != nullptr && restoredTnt->fuse == 35 &&
              restoredTnt->ownerUuid() == std::optional<EntityUuid>{ownerMob->uuid} &&
              restoredTnt->getOwner(nbtWorld) == ownerMob.get(),
          "PrimedTnt restores owner UUID and resolves owner entity");

  // 3) Chunk codec routes occupied minecraft:minecart via GeneralEntityData.
  auto cart = std::make_shared<Minecart>(nbtWorld, Vec3{4.5, 64.0, 4.5});
  cart->uuid = {91, 92, 93, 94};
  auto rider = createMob(nbtWorld, "minecraft:zombie");
  rider->setPos(4.5, 64.0, 4.5);
  rider->uuid = {95, 96, 97, 98};
  require(rider->startRiding(*cart, true, false), "zombie rides minecart");
  nbt::RootTag chunkRoot = entity_codec::emptyEntityRoot(0, 0);
  nbt::Tag cartTag = entity_codec::encodeEntityNbt(*cart, err);
  require(!cartTag.isEnd() && err.empty(), "occupied minecart encodes");
  chunkRoot.value.asCompound()["Entities"].asList().push_back(cartTag);
  const auto chunkDecoded =
      entity_codec::decodeEntityChunk(entity_codec::encodeEntityChunk(chunkRoot));
  require(chunkDecoded.status == entity_codec::DecodeStatus::Ok &&
              chunkDecoded.records.size() == 1 &&
              std::holds_alternative<entity_codec::GeneralEntityData>(
                  chunkDecoded.records[0].payload),
          "occupied minecart decodes as GeneralEntityData in entity chunk");
}

void fallingConcretePowderSturdyFace() {
  // ConcretePowderBlock.java:54-74: adjacent waterlogged block with a sturdy
  // face toward the powder must NOT harden it; an open face DOES harden it.
  auto world = floorWorld();
  // Waterlogged bottom slab above (0,64,0): its DOWN face is sturdy.
  world.rawSetBlock({0, 65, 0}, defaultState("oak_slab")
                                    .with("type", "bottom")
                                    .with("waterlogged", "true"));
  auto powderBlocked = std::make_shared<FallingBlockEntity>(
      world, Vec3{0.5, 64.05, 0.5}, defaultState("white_concrete_powder"));
  powderBlocked->setDeltaMovement(0, -0.1, 0);
  world.addEntity(powderBlocked);
  run(world, 3);
  require(world.getBlock({0, 64, 0}).is(Blocks::WHITE_CONCRETE_POWDER),
          "concrete powder does not harden through a sturdy waterlogged face");

  // Waterlogged top slab above (2,64,0): its DOWN face is open (not sturdy).
  world.rawSetBlock({2, 65, 0}, defaultState("oak_slab")
                                    .with("type", "top")
                                    .with("waterlogged", "true"));
  auto powderExposed = std::make_shared<FallingBlockEntity>(
      world, Vec3{2.5, 64.05, 0.5}, defaultState("white_concrete_powder"));
  powderExposed->setDeltaMovement(0, -0.1, 0);
  world.addEntity(powderExposed);
  run(world, 3);
  require(world.getBlock({2, 64, 0}).is(Blocks::WHITE_CONCRETE),
          "concrete powder hardens when touching an open waterlogged face");
}

void experienceOrbPickupOrder() {
  auto world = floorWorld();
  const Vec3 pos{0.5, 64, 0.5};
  auto player = std::make_shared<ServerPlayer>(world, pos, "Repair");
  world.addEntity(player);
  auto first = std::make_shared<ExperienceOrb>(world, pos, 1);
  auto second = std::make_shared<ExperienceOrb>(world, pos, 5);
  world.addEntity(first);
  world.addEntity(second);
  auto tool = withItemDamage(withItemEnchantment(
      itemStack("minecraft:diamond_pickaxe", 1), "minecraft:mending", 1), 10);
  auto item = std::make_shared<ItemEntity>(world, pos, tool, Vec3{});
  item->pickupDelay = 0;
  world.addEntity(item);
  player->onItemPickup = [&](const ItemStack &stack) {
    player->setItemSlot(EquipmentSlot::MainHand, stack);
    return stack.count;
  };
  player->getRandom().setSeed(42); // java.util.Random.nextInt(2) == 1
  player->touchNearbyEntities(world);
  require(item->isRemoved() && !first->isRemoved() && second->isRemoved(),
          "touch all items before choosing a single random experience orb");
  require(player->totalExperience == 0 &&
              player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 0,
          "the newly collected pickaxe receives Mending on the same tick");
}

void experienceOrbMendingOddDurability() {
  auto world = floorWorld();
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "P");
  world.addEntity(player);

  // 1 durability missing + 1 XP orb -> repairs 1 durability AND grants 1 XP.
  ItemStack sword = withItemDamage(
      withItemEnchantment(itemStack("minecraft:diamond_sword", 1),
                          "minecraft:mending", 1),
      1);
  player->setItemSlot(EquipmentSlot::MainHand, sword);
  auto orb1 = std::make_shared<ExperienceOrb>(world, Vec3{0.5, 64.0, 0.5}, 1);
  orb1->playerTouch(world, *player);
  require(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 0,
          "1 XP orb repairs 1 missing durability via Mending");
  require(player->totalExperience == 1,
          "Mending leaves 1 - 1*1/2 = 1 remaining XP for odd final point");

  // 3 durability missing + 5 XP orb -> repairs 3 durability, leaves 5 - 3*5/10 = 4 XP.
  player->takeXpDelay = 0;
  player->totalExperience = 0;
  ItemStack pick = withItemDamage(
      withItemEnchantment(itemStack("minecraft:diamond_pickaxe", 1),
                          "minecraft:mending", 1),
      3);
  player->setItemSlot(EquipmentSlot::MainHand, pick);
  auto orb5 = std::make_shared<ExperienceOrb>(world, Vec3{0.5, 64.0, 0.5}, 5);
  orb5->playerTouch(world, *player);
  require(player->getItemBySlot(EquipmentSlot::MainHand).damageValue() == 0,
          "5 XP orb repairs 3 missing durability via Mending");
  require(player->totalExperience == 4,
          "Mending integer formula yields 4 remaining XP for 3 damage / 5 XP");
}

void mobCanPickUpLootEquip() {
  auto world = floorWorld();
  auto zombie = createMob(world, "minecraft:zombie");
  require(zombie != nullptr, "createMob(zombie) succeeds");
  zombie->setPos(0.5, 64.0, 0.5);
  zombie->setCanPickUpLoot(true);
  world.addEntity(zombie);

  auto swordDrop = std::make_shared<ItemEntity>(
      world, Vec3{0.8, 64.0, 0.5}, itemStack("minecraft:iron_sword", 1),
      Vec3{0, 0, 0});
  swordDrop->pickupDelay = 0;
  world.addEntity(swordDrop);

  // Respect mobGriefing=false.
  world.rules.mobGriefing = false;
  world.tick();
  require(zombie->getItemBySlot(EquipmentSlot::MainHand).empty() &&
              !swordDrop->isRemoved(),
          "Mob does not pick up loot when mobGriefing is false");

  // With mobGriefing=true, equips sword and sets guaranteed drop + persistence.
  world.rules.mobGriefing = true;
  world.tick();
  require(zombie->getItemBySlot(EquipmentSlot::MainHand).id() ==
              "minecraft:iron_sword",
          "CanPickUpLoot mob equips dropped sword into MainHand");
  require(swordDrop->isRemoved(), "picked up sword ItemEntity is discarded");
  require(zombie->dropChance(EquipmentSlot::MainHand) == 2.0f &&
              zombie->isPersistenceRequired(),
          "picked up item sets guaranteed drop chance and persistenceRequired");

  // A stronger sword replaces the equipped iron sword.
  auto diamondDrop = std::make_shared<ItemEntity>(
      world, Vec3{0.8, 64.0, 0.5}, itemStack("minecraft:diamond_sword", 1),
      Vec3{0, 0, 0});
  diamondDrop->pickupDelay = 0;
  world.addEntity(diamondDrop);
  world.tick();
  require(zombie->getItemBySlot(EquipmentSlot::MainHand).id() ==
              "minecraft:diamond_sword" &&
              diamondDrop->isRemoved(),
          "CanPickUpLoot mob upgrades to higher-damage sword");
}

void generalEntityCodecMotionNormalization() {
  World world;
  world.loadChunk(0, 0);
  nbt::Tag tag = nbt::Tag::makeCompound();
  tag.put("id", nbt::Tag::makeString("minecraft:zombie"));
  tag.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(4.5),
                                        nbt::Tag::makeDouble(64.0),
                                        nbt::Tag::makeDouble(4.5)}));
  tag.put("Motion", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(15.0),
                                           nbt::Tag::makeDouble(-11.0),
                                           nbt::Tag::makeDouble(2.5)}));
  const auto decoded = entity_codec::decodeEntityNbt(world, tag);
  require(decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity,
          "general entity NBT decodes with oversized Motion");
  require(close(decoded.entity->deltaMovement.x, 0.0) &&
              close(decoded.entity->deltaMovement.y, 0.0) &&
              close(decoded.entity->deltaMovement.z, 2.5),
          "general entity NBT zeros Motion components with |v| > 10.0");
}

void flushAgainstSlabStepUp() {
  auto world = floorWorld();
  world.setBlock({1, 64, 0}, defaultState("oak_slab"), 0);
  auto zombie = createMob(world, "minecraft:zombie");
  require(zombie != nullptr, "createMob(zombie) succeeds for slab step-up");
  zombie->setPos(0.7, 64.0, 0.5); // width=0.6 -> maxX=1.0, flush against slab
  zombie->onGround = true;
  world.addEntity(zombie);

  zombie->move(world, MoverType::Self, {0.5, 0.0, 0.0});
  require(close(zombie->position.y, 64.5, 1.0e-4) &&
              close(zombie->position.x, 1.2, 1.0e-4),
          "grounded entity flush against a slab steps up onto it");
}

void worldBorderMovementAndStepUpCollisions() {
  auto world = floorWorld();
  for (int x = 3; x <= 6; ++x)
    world.rawSetBlock({x, 63, 0}, defaultState("smooth_stone"));
  world.worldBorder().setCenter(0.0, 0.0);
  world.worldBorder().setSize(10.0); // X/Z in [-5.0, 5.0]

  // Open-air movement must not bypass WorldBorder via the all-air fast path.
  auto walker = createMob(world, "minecraft:zombie");
  walker->setPos(4.4, 64.0, 0.5); // maxX = 4.7
  walker->onGround = true;
  world.addEntity(walker);
  walker->move(world, MoverType::Self, {1.0, 0.0, 0.0});
  require(walker->boundingBox().maxX <= 5.0 + 1.0e-5 &&
              walker->horizontalCollision,
          "WorldBorder blocks movement even in open air");

  // Step-up against a slab behind the border must still respect WorldBorder.
  world.setBlock({5, 64, 0}, defaultState("oak_slab"), 0);
  auto stepper = createMob(world, "minecraft:zombie");
  stepper->setPos(4.69, 64.0, 0.5); // maxX = 4.99, inside border
  stepper->onGround = true;
  world.addEntity(stepper);
  stepper->move(world, MoverType::Self, {0.5, 0.0, 0.0});
  require(stepper->boundingBox().maxX <= 5.0 + 1.0e-5,
          "WorldBorder blocks step-up past border boundary");
}

void fastFallResetProbe() {
  // Water at y=67; zombie falls from y=69.0 to y=64.5 (final box [64.5, 66.45]
  // is completely below y=67, so only the fast-fall clip probe touches water).
  auto world = floorWorld();
  world.setBlock({0, 67, 0}, defaultState("water"), 0);
  auto waterFaller = createMob(world, "minecraft:zombie");
  waterFaller->setPos(0.5, 69.0, 0.5);
  waterFaller->fallDistance = 10.0;
  world.addEntity(waterFaller);
  waterFaller->move(world, MoverType::Self, {0.0, -4.5, 0.0});
  require(!waterFaller->isInWater() &&
              close(waterFaller->fallDistance, 4.5, 1.0e-4),
          "fast-fall probe resets fallDistance when clipping through water");

  auto airWorld = floorWorld();
  auto airFaller = createMob(airWorld, "minecraft:zombie");
  airFaller->setPos(0.5, 69.0, 0.5);
  airFaller->fallDistance = 10.0;
  airWorld.addEntity(airFaller);
  airFaller->move(airWorld, MoverType::Self, {0.0, -4.5, 0.0});
  require(close(airFaller->fallDistance, 14.5, 1.0e-4),
          "fast-fall probe preserves fallDistance through air");
}

void eyeImmersionAndFluidPushingParity() {
  // 1. Eye immersion uses exact position.y + eyeHeight() (no -0.11111111).
  auto eyeWorld = floorWorld();
  eyeWorld.setBlock({0, 65, 0}, defaultState("water"), 0);
  auto zombie = createMob(eyeWorld, "minecraft:zombie");
  const double eh = zombie->eyeHeight();
  eyeWorld.addEntity(zombie);

  // Water surface at (0, 65, 0) is 65 + 8/9 ~= 65.8889.
  // eyeY = 65.94 is above water surface (old -0.1111 offset would have been submerged).
  zombie->setPos(0.5, 65.94 - eh, 0.5);
  zombie->updateFluidInteraction(eyeWorld);
  require(!zombie->isEyeInWater(),
          "eye immersion samples exact eyeY without stale -0.11111111 offset");

  zombie->setPos(0.5, 65.86 - eh, 0.5);
  zombie->updateFluidInteraction(eyeWorld);
  require(zombie->isEyeInWater(),
          "eye immersion triggers once exact eyeY is at or below fluid surface");

  // 2. Vehicle getFluidInteractionBoxForPassenger override and isPushedByFluid().
  struct DrySeatVehicle final : public Entity {
    explicit DrySeatVehicle() : Entity("minecraft:minecart") {}
    void tick(World &) override {}
    std::optional<Aabb>
    getFluidInteractionBoxForPassenger(const Entity &passenger) const override {
      const Aabb b = passenger.boundingBox().deflate(0.001);
      return Aabb{b.minX, 66.0, b.minZ, b.maxX, std::max(66.1, b.maxY), b.maxZ};
    }
  };
  struct UnpushedFluidEntity final : public Entity {
    explicit UnpushedFluidEntity() : Entity("minecraft:pig") {}
    void tick(World &) override {}
    bool isPushedByFluid() const override { return false; }
  };

  auto flowWorld = floorWorld();
  flowWorld.setBlock({0, 64, 0}, defaultState("water"), 0);
  flowWorld.setBlock({1, 64, 0}, defaultState("water").with("level", "2"), 0);

  auto dryVehicle = std::make_shared<DrySeatVehicle>();
  dryVehicle->setPos(0.5, 64.0, 0.5);
  flowWorld.addEntity(dryVehicle);
  auto rider = createMob(flowWorld, "minecraft:zombie");
  rider->setPos(0.5, 64.0, 0.5);
  flowWorld.addEntity(rider);
  require(rider->startRiding(*dryVehicle, true, false),
          "rider mounts DrySeatVehicle");
  rider->updateFluidInteraction(flowWorld);
  require(!rider->isInWater(),
          "vehicle getFluidInteractionBoxForPassenger overrides passenger fluid box");
  rider->stopRiding();

  auto pushed = createMob(flowWorld, "minecraft:zombie");
  pushed->setPos(1.5, 64.0, 0.5);
  flowWorld.addEntity(pushed);
  pushed->deltaMovement = {};
  pushed->updateFluidInteraction(flowWorld);
  require(pushed->isInWater() && pushed->deltaMovement.x > 0.0,
          "default entity with isPushedByFluid()==true is pushed by water current");

  auto unpushed = std::make_shared<UnpushedFluidEntity>();
  unpushed->setPos(1.5, 64.0, 0.5);
  flowWorld.addEntity(unpushed);
  unpushed->deltaMovement = {};
  unpushed->updateFluidInteraction(flowWorld);
  require(unpushed->isInWater() && close(unpushed->deltaMovement.x, 0.0) &&
              close(unpushed->deltaMovement.z, 0.0),
          "entity with isPushedByFluid()==false detects fluid without current push");
}

void entityIsFreeAndDefaultDismountLocation() {
  auto world = floorWorld();
  world.setBlock({1, 64, 0}, defaultState("stone"), 0);
  world.setBlock({-1, 64, 0}, defaultState("water"), 0);
  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos(0.5, 64.0, 0.5);
  world.addEntity(zombie);

  require(zombie->isFree(world, 0.0, 0.0, 0.0),
          "Entity::isFree returns true in open air");
  require(!zombie->isFree(world, 1.0, 0.0, 0.0),
          "Entity::isFree returns false when offset intersects solid block");
  require(!zombie->isFree(world, -1.0, 0.0, 0.0),
          "Entity::isFree returns false when offset intersects liquid");

  struct PlainVehicle final : public Entity {
    explicit PlainVehicle() : Entity("minecraft:pig") {}
    void tick(World &) override {}
  };
  auto vehicle = std::make_shared<PlainVehicle>();
  vehicle->setPos(2.25, 64.0, -1.5);
  const Vec3 dismount = vehicle->getDismountLocationForPassenger(world, *zombie);
  require(close(dismount.x, 2.25) &&
              close(dismount.y, vehicle->boundingBox().maxY) &&
              close(dismount.z, -1.5),
          "default Entity::getDismountLocationForPassenger returns (x, maxY, z)");
}

void insideBlockAxisOrderAndCustomShape() {
  // 1. EndPortalBlock custom entity-inside collision shape: y in [6/16, 12/16].
  auto portalWorld = floorWorld();
  portalWorld.setBlock({0, 64, 0}, defaultState("end_portal"), 0);

  auto belowItem = std::make_shared<ItemEntity>(
      portalWorld, Vec3{0.5, 64.0, 0.5}, itemStack("minecraft:stone", 1));
  belowItem->oldPosition = belowItem->position;
  portalWorld.addEntity(belowItem);
  belowItem->applyEffectsFromBlocks(portalWorld);
  require(!belowItem->portalProcess().active,
          "item strictly below EndPortalBlock slab (y in [0, 0.25]) does not trigger portal");

  auto aboveItem = std::make_shared<ItemEntity>(
      portalWorld, Vec3{0.5, 64.8, 0.5}, itemStack("minecraft:stone", 1));
  aboveItem->oldPosition = aboveItem->position;
  portalWorld.addEntity(aboveItem);
  aboveItem->applyEffectsFromBlocks(portalWorld);
  require(!aboveItem->portalProcess().active,
          "item strictly above EndPortalBlock slab (y in [0.8, 1.05]) does not trigger portal");

  auto insideItem = std::make_shared<ItemEntity>(
      portalWorld, Vec3{0.5, 64.4, 0.5}, itemStack("minecraft:stone", 1));
  insideItem->oldPosition = insideItem->position;
  portalWorld.addEntity(insideItem);
  insideItem->applyEffectsFromBlocks(portalWorld);
  require(insideItem->portalProcess().active &&
              insideItem->portalProcess().kind == PortalKind::EndPortal,
          "item overlapping EndPortalBlock slab (y in [0.375, 0.75]) triggers portal");

  // Moving sweep at y=64.8 across (0, 64, 0) must also respect the portal slab.
  auto sweepItem = std::make_shared<ItemEntity>(
      portalWorld, Vec3{-0.5, 64.8, 0.5}, itemStack("minecraft:stone", 1));
  sweepItem->oldPosition = sweepItem->position;
  portalWorld.addEntity(sweepItem);
  sweepItem->move(portalWorld, MoverType::Self, {2.0, 0.0, 0.0});
  sweepItem->applyEffectsFromBlocks(portalWorld);
  require(!sweepItem->portalProcess().active,
          "moving sweep above EndPortalBlock slab does not trigger portal");

  // 2. Axis replay order: |Z| > |X| > |Y| replays Y -> Z -> X.
  auto axisWorld = floorWorld();
  axisWorld.setBlock({0, 64, 2}, defaultState("fire"), 0);
  auto runner = createMob(axisWorld, "minecraft:zombie");
  runner->setPos(0.5, 64.0, 0.5);
  runner->oldPosition = runner->position;
  axisWorld.addEntity(runner);
  runner->move(axisWorld, MoverType::Self, {1.0, 0.0, 2.0});
  runner->applyEffectsFromBlocks(axisWorld);
  require(runner->isOnFire(),
          "|Z| > |X| > |Y| replays Y -> Z -> X and hits fire at (0, 64, 2)");
}

void smallVerticalCollisionAndNonAuthoritativeGround() {
  auto world = floorWorld();
  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos(0.5, 64.0, 0.5);
  zombie->onGround = false;
  world.addEntity(zombie);

  // Downward movement smaller than COLLISION_EPS (1e-5) must still register exact Y collision.
  zombie->move(world, MoverType::Self, {0.0, -1.0e-6, 0.0});
  require(zombie->verticalCollision && zombie->verticalCollisionBelow &&
              zombie->onGround,
          "small vertical collision (-1e-6) uses exact delta.y != movement.y");

  // Non-local-authoritative entity (ServerPlayer) with delta.y == 0 preserves onGround.
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64.0, 0.5}, "P2");
  player->onGround = true;
  world.addEntity(player);
  player->move(world, MoverType::Self, {0.2, 0.0, 0.0});
  require(player->onGround,
          "client-authoritative player preserves onGround on zero-Y move");
}

void hitGroundSupportingStateAndMountDismountVibrations() {
  auto world = floorWorld();
  world.setBlock({0, 64, 0}, defaultState("white_carpet"), 0);

  struct CapturedEvent {
    GameEventId id;
    Vec3 pos;
    Entity *source = nullptr;
    std::optional<BlockState> state;
  };
  std::vector<CapturedEvent> events;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3 pos,
                                            const GameEventContext &ctx) {
    events.push_back({id, pos, ctx.sourceEntity, ctx.affectedState});
  };

  // HIT_GROUND should report mainSupportingBlockPos state (white_carpet), not getOnPosLegacy (smooth_stone).
  auto jumper = createMob(world, "minecraft:zombie");
  jumper->setPos(0.5, 65.5, 0.5);
  world.addEntity(jumper);
  jumper->move(world, MoverType::Self, {0.0, -1.5, 0.0});
  require(std::any_of(events.begin(), events.end(),
                      [&](const CapturedEvent &e) {
                        return e.id == GameEventId::HitGround &&
                               e.source == jumper.get() &&
                               e.state.has_value() &&
                               e.state->is(Blocks::WHITE_CARPET);
                      }),
          "HitGround uses recorded supporting block state (white_carpet)");

  // Mount & dismount vibrations.
  events.clear();
  auto cart = std::make_shared<Minecart>(world, Vec3{1.5, 64.0, 0.5});
  world.addEntity(cart);
  require(jumper->startRiding(*cart, true, true), "zombie mounts minecart");
  require(std::any_of(events.begin(), events.end(),
                      [&](const CapturedEvent &e) {
                        return e.id == GameEventId::EntityMount &&
                               e.source == jumper.get() &&
                               close(e.pos.x, cart->position.x) &&
                               close(e.pos.y, cart->position.y) &&
                               close(e.pos.z, cart->position.z);
                      }),
          "startRiding(sendEvent=true) emits EntityMount at vehicle position");

  events.clear();
  jumper->stopRiding();
  require(std::any_of(events.begin(), events.end(),
                      [&](const CapturedEvent &e) {
                        return e.id == GameEventId::EntityDismount &&
                               e.source == jumper.get() &&
                               close(e.pos.x, cart->position.x) &&
                               close(e.pos.y, cart->position.y) &&
                               close(e.pos.z, cart->position.z);
                      }),
          "removeVehicle emits EntityDismount at former vehicle position");

  // sendEvent=false must not emit EntityMount; unloading must not emit EntityDismount.
  events.clear();
  require(jumper->startRiding(*cart, true, false),
          "zombie mounts minecart silently with sendEvent=false");
  require(events.empty(), "startRiding(sendEvent=false) emits no vibration");

  jumper->onUnloadFromWorld(world);
  jumper->stopRiding();
  require(events.empty(), "dismounting during unload emits no EntityDismount");
}

void airborneSubEpsNoFalseLanding() {
  auto world = floorWorld();
  auto zombie = createMob(world, "minecraft:zombie");
  // Airborne half a block above stone floor at y=63 (floor is inside the
  // padded all-air probe box, but does NOT intersect the swept AABB).
  zombie->setPos(0.5, 64.5, 0.5);
  zombie->onGround = false;
  zombie->fallDistance = 6.0;
  world.addEntity(zombie);

  zombie->move(world, MoverType::Self, {0.0, -1.0e-8, 0.0});
  require(!zombie->verticalCollision && !zombie->verticalCollisionBelow &&
              !zombie->onGround,
          "sub-EPS downward move in empty swept space must not falsely land");
  require(zombie->fallDistance >= 6.0,
          "sub-EPS airborne move preserves fallDistance without landing");
  require(close(zombie->position.y, 64.5 - 1.0e-8, 1.0e-12),
          "sub-EPS airborne move preserves exact Y displacement");

  // Even 5e-8 above the floor (still strictly above top=64.0 after -1e-8),
  // tryCollideSupportingBlockY and resolveAxis must not falsely clip to 0.
  zombie->setPos(0.5, 64.0 + 5.0e-8, 0.5);
  zombie->onGround = false;
  zombie->move(world, MoverType::Self, {0.0, -1.0e-8, 0.0});
  require(!zombie->verticalCollision && !zombie->verticalCollisionBelow &&
              !zombie->onGround,
          "sub-EPS move stopping strictly above floor top must stay airborne");

  // Positive control: flush on stone floor at y=64.0 DOES collide on -1e-8.
  zombie->setPos(0.5, 64.0, 0.5);
  zombie->onGround = false;
  zombie->move(world, MoverType::Self, {0.0, -1.0e-8, 0.0});
  require(zombie->verticalCollision && zombie->verticalCollisionBelow &&
              zombie->onGround,
          "sub-EPS downward move flush on solid floor still lands");
}

void fluidUnloadedHorizontalHaloSkipsUpdate() {
  World world;
  world.loadChunk(0, 0);
  world.rawSetBlock({0, 64, 5}, defaultState("water"));
  world.rawSetBlock({4, 64, 5}, defaultState("water"));
  world.rawSetBlock({15, 64, 5}, defaultState("water"));

  // Interior block (4, 64, 5): 1-block halo lies wholly inside loaded chunk (0, 0).
  auto probe = std::make_shared<ItemEntity>(
      world, Vec3{4.5, 64.0, 5.5}, itemStack("minecraft:stone", 1),
      Vec3{0.0, 0.0, 0.0});
  world.addEntity(probe);
  require(probe->updateFluidInteraction(world) && probe->isInWater(),
          "interior water updates normally when only chunk (0,0) is loaded");

  // West edge (0, 64, 5): box lies strictly inside chunk (0,0), but 1-block
  // horizontal halo reaches unloaded chunk (-1, 0) -> must return early.
  probe->setPos(0.5, 64.0, 5.5);
  require(!probe->updateFluidInteraction(world) && !probe->isInWater() &&
              close(probe->fluidHeight(false), 0.0),
          "water at west chunk border skips update while (-1,0) halo is unloaded");

  // Loading (-1, 0) completes the 1-block halo for (0, 64, 5).
  world.loadChunk(-1, 0);
  require(probe->updateFluidInteraction(world) && probe->isInWater() &&
              probe->fluidHeight(false) > 0.5,
          "water at west chunk border updates once (-1,0) halo chunk is loaded");

  // East edge (15, 64, 5): halo reaches unloaded chunk (1, 0) -> must skip.
  probe->setPos(15.5, 64.0, 5.5);
  require(!probe->updateFluidInteraction(world) && !probe->isInWater() &&
              close(probe->fluidHeight(false), 0.0),
          "water at east chunk border skips update while (1,0) halo is unloaded");

  world.loadChunk(1, 0);
  require(probe->updateFluidInteraction(world) && probe->isInWater() &&
              probe->fluidHeight(false) > 0.5,
          "water at east chunk border updates once (1,0) halo chunk is loaded");
}

void hitGroundReportsPostFallOnAirWhenSupportingBlockBroken() {
  auto world = floorWorld();
  world.rules.mobGriefing = true;
  world.setBlock({0, 63, 0}, defaultState("sand"), 0);
  world.setBlock({0, 64, 0}, defaultState("turtle_egg").with("eggs", "1"), 0);

  struct CapturedHitGround {
    Entity *source = nullptr;
    std::optional<BlockState> state;
  };
  std::vector<CapturedHitGround> hitGroundEvents;
  world.observers().gameEventObserver = [&](GameEventId id, Vec3,
                                            const GameEventContext &ctx) {
    if (id == GameEventId::HitGround)
      hitGroundEvents.push_back({ctx.sourceEntity, ctx.affectedState});
  };

  auto pig = createMob(world, "minecraft:pig");
  require(pig != nullptr, "pig created for turtle egg HitGround test");
  world.addEntity(pig);

  bool brokeEgg = false;
  for (int attempt = 0; attempt < 64 && !brokeEgg; ++attempt) {
    hitGroundEvents.clear();
    pig->setPos(0.5, 65.5, 0.5);
    pig->onGround = false;
    pig->mainSupportingBlockPos.reset();
    pig->fallDistance = 2.0;
    pig->move(world, MoverType::Self, {0.0, -1.5, 0.0});
    if (world.getBlock({0, 64, 0}).isAir()) {
      brokeEgg = true;
      require(pig->mainSupportingBlockPos == std::optional<Pos>{Pos{0, 64, 0}},
              "landing on turtle_egg records (0,64,0) as mainSupportingBlockPos");
      require(!hitGroundEvents.empty() &&
                  hitGroundEvents.back().source == pig.get() &&
                  hitGroundEvents.back().state.has_value() &&
                  hitGroundEvents.back().state->isAir(),
              "HitGround reports post-fallOn air state after final turtle egg breaks");
    }
  }
  require(brokeEgg, "pig landing on final turtle egg breaks it within 64 tries");
}

void sweptWaterInsideBlockDoesNotResetFallDistance() {
  auto world = floorWorld();
  world.setBlock({2, 64, 0}, defaultState("water"), 0);

  auto zombie = createMob(world, "minecraft:zombie");
  zombie->setPos(2.4, 64.0, 0.5);
  zombie->oldPosition = {1.6, 64.0, 0.5};
  zombie->fallDistance = 9.0;
  zombie->igniteForTicks(100);
  world.addEntity(zombie);

  zombie->applyEffectsFromBlocks(world, {1.6, 64.0, 0.5}, {2.4, 64.0, 0.5});
  require(zombie->remainingFireTicks <= 0 && !zombie->isOnFire(),
          "swept water inside-fluid effect still extinguishes fire");
  require(close(zombie->fallDistance, 9.0),
          "swept water inside-fluid effect does NOT reset fallDistance");
}

void baseTickPeriodicFireUsesOnFireDamageKind() {
  struct DamageKindProbe final : public Entity {
    std::vector<std::pair<DamageKind, float>> hits;
    explicit DamageKindProbe() : Entity("minecraft:pig") {}
    void tick(World &) override {}
    bool hurt(World &, DamageKind kind, float amount) override {
      hits.emplace_back(kind, amount);
      return true;
    }
  };

  auto world = floorWorld();
  auto probe = std::make_shared<DamageKindProbe>();
  probe->setPos(0.5, 64.0, 0.5);
  world.addEntity(probe);

  // Periodic burning in Entity::baseTick (remainingFireTicks % 20 == 0, not in lava)
  // must use DamageKind::OnFire (Entity.java:553-555).
  probe->igniteForTicks(40);
  probe->baseTick(world);
  require(probe->hits.size() == 1 && probe->hits[0].first == DamageKind::OnFire &&
              close(probe->hits[0].second, 1.0),
          "Entity::baseTick periodic burning deals DamageKind::OnFire");

  // Direct fire block contact still deals DamageKind::Fire (BaseFireBlock.java).
  probe->hits.clear();
  probe->applyFireBlockEffect(world, 1.0f);
  require(probe->hits.size() == 1 && probe->hits[0].first == DamageKind::Fire &&
              close(probe->hits[0].second, 1.0),
          "applyFireBlockEffect still deals DamageKind::Fire");
}
} // namespace

int main() {
  try {
    itemPhysics();
    horizontalCollision();
    collisionShapesOutsideTheirBlock();
    itemMovementSupport();
    escapeThroughEmptyCollision();
    itemMerging();
    itemRegistryAndDrops();
    itemFluids();
    slimeBounce();
    itemLifetime();
    fractionalItemDamage();
    tntBlockPriming();
    tntDisabledRule();
    tntExplosion();
    denseExplosion();
    protocolPlayerEntityIdsShareOneMonotonicNamespace();
    explosionRayRandomConsumption();
    tntChain();
    itemExplosionDamage();
    minecartExplosion();
    fallingBlock();
    sandPistonCompletion();
    minecartFall();
    minecartFluidTiming();
    hopperVehicleInsertionOrder();
    minecartIntakeAndCargo();
    minecartCauldronTiming();
    railMovement();
    poweredRail();
    poweredRailChain();
    ascendingRail();
    railBlockMetadata();
    detectorRail();
    detectorRailComparatorUpdate();
    fallingBlockIntoFireAndReplaceables();
    explosionFireAndSourceAttribution();
    railSupport();
    railCurve();
    railPistonSupport();
    railJunctionPowerSwitch();
    entityTickOrder();
    persistentUuidGeneratorIsRestartIndependent();
    entityHeightBoundaries();
    storageEntityImport();
    clipTraversal();
    noGravityPhysicsEntities();
    itemMergeCandidateOrder(false);
    itemMergeCandidateOrder(true);
    itemMergeIndexControl();
    itemMergeSectionIndex();
    itemMergeOwnerBoundaryAndResistance();
    primedTntFluidInteractionAndOwnerRoundTrip();
    fallingConcretePowderSturdyFace();
    experienceOrbPickupOrder();
  experienceOrbMendingOddDurability();
    mobCanPickUpLootEquip();
    generalEntityCodecMotionNormalization();
    flushAgainstSlabStepUp();
    worldBorderMovementAndStepUpCollisions();
    fastFallResetProbe();
    eyeImmersionAndFluidPushingParity();
    entityIsFreeAndDefaultDismountLocation();
    insideBlockAxisOrderAndCustomShape();
    smallVerticalCollisionAndNonAuthoritativeGround();
    hitGroundSupportingStateAndMountDismountVibrations();
    airborneSubEpsNoFalseLanding();
    fluidUnloadedHorizontalHaloSkipsUpdate();
    hitGroundReportsPostFallOnAirWhenSupportingBlockBroken();
    sweptWaterInsideBlockDoesNotResetFallDistance();
    baseTickPeriodicFireUsesOnFireDamageKind();
    std::cout << "entity tests passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "entity test failed: " << e.what() << '\n';
    return 1;
  }
}
