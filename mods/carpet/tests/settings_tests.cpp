#include "rules.hpp"
#include "redstone.hpp"
#include "state.hpp"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/level/world.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace tuff;
using namespace tuff::command;

static void check(bool value, std::string label) {
  if (!value)
    throw std::runtime_error(label);
}

int main() {
  namespace fs = std::filesystem;
  World w;
  w.loadChunk(0, 0);
  w.loadChunk(1, 0);
  Dispatcher d;
  registerVanillaCommands(d);
  Context ctx;
  ctx.world = &w;
  ctx.dispatcher = &d;
  Source src;
  src.world = &w;
  src.permissionLevel = 4;
  src.position = {4, 64, 4};
  auto run = [&](std::string cmd, bool ok = true) {
    src.messages.clear();
    src.hadFailure = false;
    const auto rc = d.run(cmd, src, ctx);
    check((rc > 0 && !src.hadFailure) == ok, cmd + " rc=" + std::to_string(rc));
  };
  auto has = [&](std::string text) {
    for (auto &m : src.messages)
      if (m.key.find(text) != std::string::npos)
        return true;
    return false;
  };
  auto suggests = [&](std::string command) {
    for (const auto &message : src.messages) {
      const auto *parts = message.component ? message.component->get("extra") : nullptr;
      if (!parts)
        continue;
      for (const auto &part : parts->asList()) {
        const auto *click = part.get("click_event");
        if (click && click->get("action")->asString() == "suggest_command" &&
            click->get("command")->asString() == command)
          return true;
      }
    }
    return false;
  };
  auto temp = fs::temp_directory_path() / ("tuff-carpet-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  check(fs::create_directory(temp), "scratch");
  std::ofstream(temp / "carpet.conf") << "pushLimit 14\notherMod keep\n";
  carpet::loadSettings(temp, ctx, false);
  check(carpet::pushLimit == 14, "read carpet.conf");
  run("carpet");
  check(has("- pushLimit ") && !has("hopperCounters") && has("Browse categories:"), "home overrides");
  run("carpet list defaults");
  check(has("[14]") && !has("hopperCounters"), "startup values");
  run("carpet list PUSHL");
  check(has("- pushLimit ") && !has("railPowerLimit"), "search by name");
  run("carpet list piston");
  check(has("- pushLimit "), "search by description");
  src.silent = true;
  run("carpet");
  check(src.messages.empty(), "silent source");
  src.silent = false;
  src.permissionLevel = 2;
  run("carpet carpetCommandPermissionLevel");
  check(!suggests("/carpet carpetCommandPermissionLevel 4"), "restricted rule");
  src.permissionLevel = 4;
  run("carpet customMOTD \xc2\xa7" "bHello");
  check(!has("Change permanently"), "disallowed character in click command");
  run("carpet customMOTD _");
  run("carpet pushLimit 0", false);
  run("carpet pushLimit 1025", false);
  run("carpet pushLimit 12");
  check(suggests("/carpet setDefault pushLimit 12"), "save suggestion");
  run("carpet list defaults");
  check(has("[14]"), "viewing and runtime changes preserve startup values");
  for (int x = 2; x < 15; ++x)
    w.setBlock({x, 66, 4}, defaultState("stone"));
  auto resolve = [&] {
    PistonStructureResolver r(w, {1, 66, 4}, Direction::East, true);
    return r.resolve() && r.toPush().size() == 13;
  };
  check(!resolve(), "normal piston limit");
  run("carpet setDefault pushLimit 13");
  check(resolve(), "13 blocks");
  run("carpet pushLimit 12");
  carpet::loadSettings(temp, ctx, false);
  check(resolve(), "reload saved limit");
  run("carpet removeDefault pushLimit");
  check(!resolve(), "restore compiled default");
  std::string line;
  std::ifstream(temp / "carpet.conf") >> line;
  check(line == "otherMod", "preserve unknown settings");
  run("carpet hardcodeTNTangle 0");
  PrimedTnt t(w, {0, 70, 0});
  check(t.deltaMovement.z == -0.02 && t.deltaMovement.y == 0.2, "fixed angle");
  run("carpet hardcodeTNTangle nan", false);
  run("carpet carpetCommandPermissionLevel 4");
  src.permissionLevel = 2;
  run("carpet pushLimit 32", false);
  src.permissionLevel = 4;
  run("carpet commandTick false");
  run("tick freeze", false);
  run("carpet commandTick ops");
  run("carpet structureBlockLimit 128", false);
  run("carpet structureBlockLimit 96");
  run("carpet structureBlockIgnored minecraft:invalid_unknown", false);
  run("carpet structureBlockIgnored minecraft:air");
  const Pos origin{1, 66, 4};
  w.setBlock(origin, Blocks::STRUCTURE_BLOCK.defaultState(), 2);
  auto structure = structureBlockEntityAt(w, origin);
  check(bool(structure), "structure block");
  auto tag = saveBlockEntityWithId(*structure);
  tag.put("sizeX", nbt::Tag::makeInt(100));
  auto loaded = blockEntityCast<StructureBlockEntity>(
      loadBlockEntityFromNbt(tag, Blocks::STRUCTURE_BLOCK.defaultState()));
  check(loaded && loaded->structureSize.x == 96, "custom structure limit");
  structure->structureName = "test:carpet";
  structure->structurePos = {13, 0, 0};
  structure->structureSize = {2, 1, 1};
  check(structure->saveStructure(w, origin, false) &&
        w.savedStructureTemplates.at("test:carpet").blocks.size() == 1, "skip air");
  run("carpet commandPlayer false");
  run("player Bot spawn", false);
  run("distance from 0.0 64 0.0 to 3.0 64 4.0");
  check(has("5.00"), "distance");
  run("info block 2 66 4");
  check(has("stone"), "info");
  run("spawn mobcaps");
  check(has("Mobcaps"), "mobcaps");
  run("spawn tracking start");
  run("spawn tracking stop");
  run("profile health 20");
  ctx.tickTimes.fill(7000000);
  for (int i = 0; i < 21; ++i)
    carpet::monitorTick(ctx, [](auto, auto) {});
  run("profile report");
  check(has("MSPT=7."), "profile mean");
  carpet::loadSettings(temp, ctx, true);
  run("carpet pushLimit 15");
  check(!has("Change permanently"), "no save offer in read-only mode");
  run("carpet setDefault pushLimit 15", false);
  std::ofstream(temp / "carpet.conf") << "locked\npushLimit 18\n";
  carpet::loadSettings(temp, ctx, false);
  run("carpet pushLimit");
  check(!suggests("/carpet pushLimit 12"), "locked view");
  run("carpet pushLimit 8", false);
  check(carpet::pushLimit == 18, "locked file");
  fs::remove(temp / "carpet.conf");
  fs::remove(temp);
  std::cout << "Carpet settings passed\n";
}
