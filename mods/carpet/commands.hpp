#pragma once
#include "player_commands.hpp"
#include "rules.hpp"
#include "state.hpp"
#include "settings_menu.hpp"
#include <iomanip>
#include <sstream>
#include <tuff/world/block/entity/containers.hpp>
namespace tuff::carpet {
inline void installCounters(Dispatcher &dispatcher) {
  auto root = literal("counter");
  root.require([](const Source &) { return hopperCounters; });
  auto report = [](std::size_t index, bool reset, bool real) {
    return [=](const Context &ctx, Source &src, const Args &) {
      if (!hopperCounters)
        return fail(src, "Enable /carpet hopperCounters true first");
      auto *level = src.world ? src.world : ctx.world;
      if (!level)
        return fail(src, "World unavailable");
      if (ctx.worlds)
        if (auto *overworld = ctx.worlds->find("minecraft:overworld"))
          level = overworld->world.get();
      // DyeColor.getTextColor in 26.1, ordered by dye id.
      static constexpr std::string_view dyes[]{
          "#ffffff", "#ff681f", "#ff00ff", "#9ac0cd",
          "#ffff00", "#bfff00", "#ff69b4", "#808080",
          "#d3d3d3", "#00ffff", "#a020f0", "#0000ff",
          "#8b4513", "#00ff00", "#ff0000", "#000000"};
      auto decimal = [](double n, int digits) {
        std::ostringstream s;
        s << std::fixed << std::setprecision(digits) << n;
        return s.str();
      };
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
        if (any)
          menu::Line{}.send(src);
        any = true;
        const std::string name(colors[i]);
        if (!c.start) {
          menu::Line{}.add(name, dyes[i]).add(" hasn't started counting yet").send(src);
          continue;
        }
        std::int64_t sum = 0;
        for (auto &[_, n] : c.items)
          sum += n;
        using namespace std::chrono;
        auto ticks = std::max<std::int64_t>(1, real
            ? duration_cast<milliseconds>(steady_clock::now() - c.realStart).count() / 50
            : level->gameTime() - *c.start);
        auto rate = [&](auto n) { return decimal(n * 72000.0 / ticks, 1); };
        menu::Line header;
        const std::string clock = real ? " - real time" : "";
        if (sum == 0)
          header.add("No items for ").add(name, dyes[i]).add(" yet (" +
              decimal(ticks / 1200., 2) + " min." + clock + ")");
        else
          header.add("Items for ").add(name, dyes[i]).add(" (")
              .add(decimal(ticks / 1200., 2), "white", true)
              .add(" min" + clock + "), total: ").add(std::to_string(sum), "white", true)
              .add(", (").add(rate(sum), "white", true).add("/h):");
        header.add(" [X]", "dark_red", true).command("/counter " + name + " reset", "reset").send(src);
        std::vector<std::pair<std::string, std::int64_t>> sorted(c.items.begin(), c.items.end());
        std::stable_sort(sorted.begin(), sorted.end(),
                         [](const auto &a, const auto &b) { return a.second > b.second; });
        for (const auto &[id, n] : sorted) {
          const auto key = (findBlockByName(id) ? "block.minecraft." : "item.minecraft.") +
                           id.substr(id.find(':') + 1);
          menu::Line{}.add(" - ", "gray").translated(key, id).add(": ", "gray")
              .add(std::to_string(n), "white", true).add(", ", "gray")
              .add(rate(n), "white", true).add("/h").send(src);
        }
      }
      if (reset)
        src.success(index == counters.size() ? "Restarted all counters"
                    : "Restarted " + std::string(colors[index]) + " counter");
      else if (!any)
        src.success("No items have been counted yet.");
      return 1;
    };
  };
  root.executes(report(counters.size(), false, false));
  root.then(literal("reset").executes(report(counters.size(), true, false)));
  for (std::size_t i = 0; i < counters.size(); ++i)
    root.then(literal(std::string(colors[i])).executes(report(i, false, false))
        .then(literal("realtime").executes(report(i, false, true)))
        .then(literal("reset").executes(report(i, true, false))));
  dispatcher.registerCommand(std::move(root));
}

void installCommands(Dispatcher &dispatcher) {
  installPlayer(dispatcher);
  installSettings(dispatcher);
  installModules(dispatcher);
  installCounters(dispatcher);
}
} // namespace tuff::carpet
