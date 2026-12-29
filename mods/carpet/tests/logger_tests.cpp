#include "monitor.hpp"
#include "rules.hpp"
#include "state.hpp"
#include <tuff/commands/builtin_commands.hpp>
#include <tuff/core/tick_rate.hpp>
#include <tuff/world/entity/player.hpp>
#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace tuff;
using namespace tuff::command;

static void check(bool ok, const std::string &label) {
  if (!ok)
    throw std::runtime_error(label);
}

int main() {
  World world;
  world.loadChunk(0, 0);
  auto alice = std::make_shared<ServerPlayer>(world, Vec3{1, 64, 1}, "Alice");
  auto bob = std::make_shared<ServerPlayer>(world, Vec3{3, 64, 1}, "Bob");
  world.addEntity(alice);
  world.addEntity(bob);
  Dispatcher d;
  registerVanillaCommands(d);
  TickRateManager ticks;
  Context ctx;
  Source src;
  ctx.world = src.world = &world;
  ctx.dispatcher = &d;
  ctx.ticks = &ticks;
  ctx.averageTickTimeNanos = 8000000;
  auto run = [&](std::string cmd, bool ok = true) {
    src.messages.clear();
    src.hadFailure = false;
    const auto rc = d.run(cmd, src, ctx);
    check((rc > 0 && !src.hadFailure) == ok, cmd);
  };
  auto clickable = [&](const std::string &cmd) {
    for (const auto &message : src.messages) {
      auto *extra = message.component ? message.component->get("extra") : nullptr;
      if (!extra)
        continue;
      for (const auto &part : extra->asList()) {
        auto *click = part.get("click_event");
        if (click && part.get("hover_event") && click->get("action")->asString() == "run_command" &&
            click->get("command")->asString() == cmd)
          return true;
      }
    }
    return false;
  };
  auto step = [&](int count) {
    for (int i = 0; i < count; ++i)
      carpet::monitorTick(ctx, [](auto, auto) { throw std::runtime_error("chat HUD"); });
    std::map<std::string, std::string> updates;
    carpet::monitor::flushHud([&](std::string_view name, std::string_view text) {
      updates.emplace(name, text);
    });
    return updates;
  };
  carpet::defaultLoggers = "mobcaps nether,tps";
  carpet::monitor::loggerConnected("Alice");
  carpet::monitor::loggerConnected("Bob");
  carpet::defaultLoggers = "none";
  run("log", false);
  run("log clear Missing", false);
  run("log packets on bOb");
  src.entity = alice.get();
  src.name = "Alice";
  run("log");
  check(clickable("/log tps") && clickable("/log mobcaps") &&
        !clickable("/log mobcaps nether") && clickable("/log mobcaps end") &&
        clickable("/log counter light_blue"), "menu actions");
  auto choices = d.suggestions("log mobcaps n", src).texts;
  check(std::ranges::find(choices, "nether") != choices.end(), "option suggestions");
  run("log nonexistent", false);
  run("log tnt bad", false);
  run("log explosions bad", false);
  run("log pathfinding 35");
  run("log pathfinding clear");
  run("log packets");
  run("log counter \"red,blue\"");
  carpet::counters[14].reset(world);
  carpet::counters[14].items["minecraft:stone"] = 3;
  carpet::monitor::packetIn();
  carpet::monitor::packetOut();
  carpet::monitor::packetOut();
  check(step(19).empty(), "early HUD");
  auto updates = step(1);
  check(updates.at("Alice") ==
        "TPS: 20.0  MSPT: 8.0\n--UNAVAILABLE--\nred: 3, 216000/h, 0.0 min\n"
        "blue: -, -/h, - min\nI/1 O/2", "combined HUD");
  check(updates.at("Bob").ends_with("I/1 O/2"), "shared packet snapshot");
  run("log clear Bob");
  run("log mobcaps clear");
  updates = step(1);
  check(updates.at("Bob").empty() && updates.at("Alice").empty(), "clear footer");
  ticks.setFrozen(true);
  updates = step(19);
  check(!updates.contains("Bob") && updates.at("Alice").starts_with("TPS: 0.0") &&
        updates.at("Alice").ends_with("I/0 O/0"), "freeze and packet reset");
  ticks.requestGameToSprint(40);
  check(step(20).at("Alice").starts_with("TPS: 125.0"), "sprint");
  run("log clear");
  carpet::defaultLoggers = "tps";
  carpet::monitor::loggerConnected("Alice");
  check(step(1).at("Alice").empty() && step(20).empty(), "no re-subscription");
  carpet::commandLog = "ops";
  run("log tps", false);
  std::cout << "Carpet logger tests passed\n";
}
