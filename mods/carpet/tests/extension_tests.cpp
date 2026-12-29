#include "rules.hpp"
#include "extra_rules.hpp"
#include <tuff/commands/builtin_commands.hpp>
#include <tuff/simulation/fluid/fluid_flow_core.hpp>
#include <tuff/world/block/entity/sculk_entities.hpp>
#include <tuff/world/entity/entity_base.hpp>
#include <tuff/world/entity/item/primed_tnt.hpp>
#include <tuff/world/level/world.hpp>
#include <tuff/world/level/world_observers.hpp>
#include <tuff/world/levelgen/worldgen.hpp>
#include <iostream>
#include <stdexcept>

using namespace tuff;
using namespace tuff::command;

static void check(bool value, std::string msg) {
  if (!value)
    throw std::runtime_error(msg);
}

int main() {
  World world;
  for (int x = -2; x <= 2; ++x)
    for (int z = -2; z <= 2; ++z)
      world.loadChunk(x, z);
  Dispatcher d;
  registerVanillaCommands(d);
  Context ctx;
  ctx.dispatcher = &d;
  Source src;
  src.world = ctx.world = &world;
  src.permissionLevel = 4;
  auto run = [&](std::string cmd, int expected = 1) {
    src.messages.clear();
    src.hadFailure = false;
    int rc = d.run(cmd, src, ctx);
    check(rc == expected && !src.hadFailure, cmd + " got " + std::to_string(rc));
  };
  run("draw ball 5 64 5 1 stone", 19);
  run("draw sphere 5 64 5 1 dirt replace stone", 18);
  check(world.getBlock({5,64,5}).is(Blocks::STONE), "sphere hollow");
  run("draw diamond 5 70 5 2 glass", 6);
  run("draw cuboid 5 75 5 1 3 x stone", 27);
  run("draw cylinder 5 80 5 2 2 z stone", 42);
  run("draw cone 5 90 5 2 2 up y glass", 10);
  run("draw pyramid 5 95 5 2 2 down y stone", 10);
  run("carpet liquidDamageDisabled true");
  using fluid_sim::detail::canHoldAnyFluid;
  check(!canHoldAnyFluid(Blocks::TORCH.defaultState()) &&
        canHoldAnyFluid(Blocks::WATER.defaultState()) &&
        canHoldAnyFluid(Blocks::AIR.defaultState()), "flow protection");
  run("carpet liquidDamageDisabled false");
  check(canHoldAnyFluid(Blocks::TORCH.defaultState()), "restore flow");
  const Pos sensor{2, 115, 2};
  world.setBlock(sensor, Blocks::SCULK_SENSOR.defaultState());
  auto be = world.getBlockEntity<SculkSensorBlockEntity>(sensor);
  check(be && be->makeVibrationUser().radius == 8, "default range");
  run("carpet sculkSensorRange 16");
  world.gameEvent(GameEventId::BlockPlace, Pos{12, 115, 2});
  for (int i = 0; i < 10; ++i)
    world.tick();
  check(world.getBlock(sensor).getView("sculk_sensor_phase") == "active", "live sensor range");
  run("carpet sculkSensorRange 8");
  run("carpet mergeTNT true");
  world.setBlock({6,129,6}, Blocks::STONE.defaultState());
  auto makeTnt = [&](int fuse) {
    auto tnt = std::make_shared<PrimedTnt>(world, Vec3{6.5,130,6.5}, Vec3{});
    tnt->fuse = fuse;
    world.addEntity(tnt);
    return tnt;
  };
  auto first = makeTnt(2), same = makeTnt(2), other = makeTnt(3);
  first->mergeReady = true;
  first->tick(world);
  check(first->mergedTnt == 2 && same->isRemoved() && !other->isRemoved(), "merge only equal fuse");
  other->discard();
  int blasts = 0;
  world.observers().explosionObserver = [&](auto, auto, auto) { ++blasts; };
  first->tick(world);
  check(blasts == 2, "preserve explosions");
  run("carpet mergeTNT false");
  const worldgen::WorldgenRegistries registries;
  auto structure = [&](std::string id, std::string rule, std::string mob, bool piece) {
    World w;
    w.loadChunk(0, 0);
    auto *chunk = w.chunkMap().findWorldChunk(0, 0);
    worldgen::StructureStart start;
    start.structureId = id;
    start.chunkPos = {0, 0};
    for (int x : {0, 10}) {
      worldgen::StructurePiece p;
      p.boundingBox = {x, 50, 0, x+3, 80, 15};
      start.pieces.push_back(p);
    }
    check(worldgen::setStructureStart(*chunk, start), "seed " + id);
    worldgen::addStructureReference(*chunk, id, {0, 0});
    auto lookup = [&](int x) { return structureSpawnOverrideAt(w, registries, MobCategory::Monster, {x,64,5}); };
    check(!lookup(1), "default " + id);
    run("carpet " + rule + " true");
    check(lookup(1) && lookup(1)->spawns.front().entityType == mob &&
          bool(lookup(6)) != piece, "spawn override bounds " + id);
    run("carpet " + rule + " false");
    check(!lookup(1), "restore " + id);
  };
  structure("minecraft:desert_pyramid", "huskSpawningInTemples", "minecraft:husk", false);
  structure("minecraft:end_city", "shulkerSpawningInEndCities", "minecraft:shulker", true);
  structure("minecraft:bastion_remnant", "piglinsSpawningInBastions", "minecraft:piglin_brute", true);
  std::cout << "Carpet shapes, fluids, sensor, TNT and structure spawns passed\n";
}
