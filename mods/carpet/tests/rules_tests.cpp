#include "tuff/commands/command.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/level/world.hpp"
#include <iostream>
#include <stdexcept>

using namespace tuff;
using namespace tuff::command;

static void check(bool ok, const std::string &what) {
  if (!ok)
    throw std::runtime_error(what);
}

int main() {
  World world;
  world.loadChunk(0, 0);
  Dispatcher dispatcher;
  registerVanillaCommands(dispatcher);
  Context ctx;
  ctx.world = &world;
  ctx.dispatcher = &dispatcher;
  Source src;
  src.world = &world;
  src.permissionLevel = 4;
  src.position = {8.5, 64, 8.5};
  auto run = [&](std::string cmd) {
    src.messages.clear();
    src.hadFailure = false;
    int code = dispatcher.run(cmd, src, ctx);
    check(code == 1 && !src.hadFailure, cmd);
  };
  auto contains = [&](std::string text) {
    for (const auto &msg : src.messages)
      if (msg.key.find(text) != std::string::npos)
        return true;
    return false;
  };
  run("carpet hopperCounters");
  check(contains("false"), "opt-in counter");
  world.setBlock({2, 63, 2}, defaultState("red_wool"));
  const Pos pos{2, 64, 2};
  world.setBlock(pos, defaultState("hopper"));
  auto h = hopperEntityAt(world, pos);
  check(bool(h), "hopper");
  h->setItem(0, itemStack("minecraft:stone", 63));
  h->setItem(2, itemStack("minecraft:apple", 4));
  world.tick();
  check(!h->isEmpty(), "disabled");
  run("carpet hopperCounters true");
  world.tick();
  check(h->isEmpty() && h->cooldownTime == 8, "wake, count all slots, apply cooldown");
  run("counter red");
  check(contains("total: 67,") && contains("minecraft:stone: 63") &&
        contains("minecraft:apple: 4"), "counter contents");
  run("counter blue");
  check(contains("blue hasn't started"), "independent colors");
  src.permissionLevel = 0;
  run("counter red reset");
  src.permissionLevel = 4;
  run("counter red realtime");
  check(contains("No items for red yet"), "reset");
  h->setItem(0, itemStack("minecraft:apple", 1));
  h->setChanged(world);
  world.setBlock({3, 64, 2}, defaultState("redstone_block"));
  for (int i = 0; i < 10; ++i)
    world.tick();
  check(!h->isEmpty(), "locked hopper");
  world.setBlock({3, 64, 2}, defaultState("air"));
  world.tick();
  check(h->isEmpty(), "unlocked hopper");
  run("counter red");
  check(contains("total: 1,"), "only one transfer");
  run("carpet hopperCounters false");
  PrimedTnt ordinary(world, {1, 70, 1});
  check(ordinary.deltaMovement.horizontalDistanceSqr() > 0, "vanilla primer");
  run("carpet tntPrimerMomentumRemoved true");
  PrimedTnt primed(world, {1, 70, 1});
  check(primed.deltaMovement.horizontalDistanceSqr() == 0 &&
        primed.deltaMovement.y == double(0.2f), "vertical momentum");
  PrimedTnt restored(world, {1, 70, 1}, {1, 2, 3});
  check(restored.deltaMovement.x == 1, "saved TNT velocity");
  run("carpet tntDoNotUpdate true");
  world.setBlock({1, 80, 2}, defaultState("redstone_block"));
  world.setBlock({1, 80, 1}, defaultState("tnt"));
  check(world.getBlock({1, 80, 1}).is(Blocks::TNT), "skip onPlace");
  world.setBlock({2, 80, 1}, defaultState("redstone_block"));
  check(world.getBlock({1, 80, 1}).isAir(), "keep neighbor updates");
  auto player = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64, 8.5}, "Test");
  player->creative = false;
  world.addEntity(player);
  player->takeXpDelay = 2;
  ExperienceOrb xp(world, player->position, 3);
  xp.count = 4;
  xp.playerTouch(world, *player);
  check(xp.count == 4, "normal XP cooldown");
  run("carpet xpNoCooldown true");
  xp.playerTouch(world, *player);
  check(xp.isRemoved() && player->totalExperience == 12, "merged XP");
  run("carpet explosionNoBlockDamage true");
  Pos glass{10, 64, 8};
  world.setBlock(glass, defaultState("glass"));
  auto blast = world.explode(nullptr, {9.5, 64.5, 8.5}, 2, true);
  check(blast.blockCount == 0 && world.getBlock(glass).is(Blocks::GLASS) &&
        player->health() < 20, "keep blocks but damage entities");
  run("carpet explosionNoBlockDamage false");
  world.explode(nullptr, {9.5, 64.5, 8.5}, 2, false);
  check(world.getBlock(glass).isAir(), "restore blast");
  run("player Bot spawn at 5 65 5 facing 0 0");
  check(world.players().size() == 2, "integrated player command");
  run("player Bot kill");
  std::cout << "Carpet rules passed\n";
}
