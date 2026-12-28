#pragma once
#include "player_commands.hpp"
#include "rules.hpp"
#include "state.hpp"
#include <tuff/world/block/entity/containers.hpp>
namespace tuff::carpet {
inline void installCounters(Dispatcher &dispatcher) {
  auto root = literal("counter");
  auto report = [](std::size_t index, bool reset, bool real) {
    return [=](const Context &ctx, Source &src, const Args &) {
      if (!hopperCounters)
        return fail(src, "Enable /carpet hopperCounters true first");
      auto *level = src.world ? src.world : ctx.world;
      if (!level)
        return fail(src, "World unavailable");
      if (reset && src.permissionLevel < 2)
        return fail(src, "Reset requires permission level 2");
      bool any = false;
      for (std::size_t i = 0; i < counters.size(); ++i) {
        if (index != counters.size() && i != index)
          continue;
        auto &c = counters[i];
        if (reset) {
          c.reset(*level);
          continue;
        }
        if (index == counters.size() && c.items.empty())
          continue;
        any = true;
        std::int64_t sum = 0;
        for (auto &[_, n] : c.items)
          sum += n;
        using namespace std::chrono;
        double seconds = real ? duration<double>(steady_clock::now() - c.realStart).count()
            : (level->gameTime() - c.start.value_or(level->gameTime())) / 20.0;
        src.success(std::string(colors[i]) + ": " + std::to_string(sum) + " items, " +
                    std::to_string(std::llround(sum * 3600.0 / std::max(0.05, seconds))) +
                    (real ? "/h (real)" : "/h (game)"));
        for (auto &[id, n] : c.items)
          src.success(id + " x " + std::to_string(n));
      }
      if (reset)
        src.success("Counter reset");
      else if (!any)
        src.success("No items counted");
      return 1;
    };
  };
  root.executes(report(counters.size(), false, false));
  root.then(literal("reset").requiresPermission(2).executes(report(counters.size(), true, false)));
  for (std::size_t i = 0; i < counters.size(); ++i)
    root.then(literal(std::string(colors[i])).executes(report(i, false, false))
        .then(literal("realtime").executes(report(i, false, true)))
        .then(literal("reset").requiresPermission(2).executes(report(i, true, false))));
  dispatcher.registerCommand(std::move(root));
}

void installCommands(Dispatcher &dispatcher) {
  installPlayer(dispatcher);
  installSettings(dispatcher);
  installModules(dispatcher);
  installCounters(dispatcher);
}
} // namespace tuff::carpet
