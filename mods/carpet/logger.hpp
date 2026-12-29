#pragma once
#include "common.hpp"
#include "monitor.hpp"
#include "player_commands.hpp"
#include "settings_menu.hpp"
#include "state.hpp"
#include <tuff/core/tick_rate.hpp>
#include <iomanip>
#include <sstream>

namespace tuff::carpet::monitor {

// LoggerRegistry.registerLoggers and Logger.isOptionValid, Carpet 26.1.
// Only tnt and explosions have strict options. A missing option is distinct
// from an explicitly supplied empty quoted string.
struct Logger {
  std::string initial;
  std::vector<std::string> options;
  bool hud;
  bool strict = false;
};

inline const std::map<std::string, Logger> &loggers() {
  static const std::map<std::string, Logger> registry{
      {"counter", {"white", std::vector<std::string>(std::begin(colors), std::end(colors)), true}},
      {"explosions", {"brief", {"brief", "full"}, false, true}},
      {"fallingBlocks", {"brief", {"brief", "full"}, false}},
      {"mobcaps", {"dynamic", {"dynamic", "overworld", "nether", "end"}, true}},
      {"packets", {"", {}, true}},
      {"pathfinding", {"20", {"2", "5", "10"}, false}},
      {"projectiles", {"brief", {"brief", "full"}, false}},
      {"tnt", {"brief", {"brief", "full"}, false, true}},
      {"tps", {"", {}, true}},
  };
  return registry;
}

inline std::set<std::string> connected;
void refreshAudience();

using Subscription = std::map<std::string, std::string>;
inline std::map<std::string, Subscription> subscriptions;

inline Subscription &subscription(const std::string &name) {
  auto [it, fresh] = subscriptions.try_emplace(name);
  if (fresh) {
    std::istringstream csv(defaultLoggers);
    for (std::string entry; std::getline(csv, entry, ',');) {
      auto space = entry.find(' ');
      auto key = entry.substr(0, space);
      if (auto log = loggers().find(key); log != loggers().end())
        it->second.emplace(key, space == std::string::npos ? log->second.initial
                                                          : entry.substr(space + 1));
    }
  }
  return it->second;
}

inline int listLogs(const Context &, Source &src, const Args &) {
  auto *player = dynamic_cast<ServerPlayer *>(src.entity);
  if (!player)
    return fail(src, "For players only");
  const auto &sub = subscription(player->username);
  menu::Line().add("_____________________").send(src);
  menu::Line().add("Available logging options:").send(src);
  for (const auto &[key, log] : loggers()) {
    menu::Line line;
    line.add(" - " + key + ": ");
    const auto it = sub.find(key);
    const bool subscribed = it != sub.end();
    const auto cmd = "/log " + key;
    if (log.options.empty()) {
      if (subscribed)
        line.add("Subscribed ", "green");
      else
        line.add("[Subscribe] ", "gray").command(cmd, "subscribe to " + key);
    }
    for (const auto &option : log.options) {
      const auto label = "[" + option + "] ";
      if (subscribed && folded(it->second) == option)
        line.add(label, "green");
      else
        line.add(label, subscribed ? "white" : "gray")
            .command(cmd + " " + option, "subscribe to " + key + " " + option);
    }
    if (subscribed)
      line.add("[X]", "white", true, true).command(cmd, "Click to unsubscribe");
    line.send(src);
  }
  return 1;
}

enum class LogAction { Toggle, Clear, ClearAll, Subscribe };

inline auto changeLog(LogAction action) {
  return [action](const Context &ctx, Source &src, const Args &args) {
    auto *player = args.has("player") ? findPlayer(ctx, src, args.getString("player"))
                                     : dynamic_cast<ServerPlayer *>(src.entity);
    if (!player || player->isRemoved())
      return fail(src, "No player specified");
    const auto &name = player->username;
    auto &sub = subscription(name);
    if (action == LogAction::ClearAll) {
      if (std::ranges::any_of(sub, [](const auto &entry) { return loggers().at(entry.first).hud; }))
        pendingHud[name].clear();
      sub.clear();
      refreshAudience(); // Retain first-join state even with no subscriptions.
      src.success("Unsubscribed from all logs");
      return 1;
    }
    const auto &key = args.getString("logger");
    const auto it = loggers().find(key);
    if (it == loggers().end())
      return fail(src, "Unknown logger: " + key);
    const auto &log = it->second;
    if (action == LogAction::Clear || (action == LogAction::Toggle && sub.contains(key))) {
      if (log.hud && !sub.empty())
        pendingHud[name].clear();
      sub.erase(key);
      refreshAudience();
      src.success(action == LogAction::Clear ? "Unsubscribed from " + key
                                            : name + " unsubscribed from " + key + ".");
      return 1;
    }
    const auto &option = action == LogAction::Toggle ? log.initial : args.getString("option");
    if (log.strict && std::ranges::find(log.options, option) == log.options.end())
      return fail(src, "Invalid option: " + option);
    sub[key] = option;
    src.success(action == LogAction::Toggle ? name + " subscribed to " + key + "."
                                            : "Subscribed to " + key + "(" + option + ")");
    refreshAudience();
    return 1;
  };
}

inline void installLog(Dispatcher &d) {
  auto names = [](const Context *ctx, const Source &src, const Args &) {
    std::vector<std::string> result;
    auto collect = [&](World &w) {
      for (auto *entity : w.players())
        if (auto *p = dynamic_cast<ServerPlayer *>(entity); p && !p->isRemoved())
          result.push_back(p->username);
    };
    if (ctx)
      forLevels(*ctx, src, collect);
    else if (src.world)
      collect(*src.world);
    return result;
  };
  std::vector<std::string> keys;
  for (const auto &entry : loggers())
    keys.push_back(entry.first);
  auto options = [](const Context *, const Source &, const Args &args) {
    if (args.has("logger"))
      if (auto it = loggers().find(args.getString("logger")); it != loggers().end())
        return it->second.options;
    return std::vector<std::string>{};
  };
  auto clear = changeLog(LogAction::ClearAll);
  auto subscribe = changeLog(LogAction::Subscribe);
  auto root = literal("log");
  root.require([](const Source &s) { return enabled(commandLog, s); }).executes(listLogs);
  root.then(literal("clear").executes(clear)
      .then(argument("player", Kind::StringWord).suggests(names).executes(clear)));
  root.then(argument("logger", Kind::StringWord).suggests(std::move(keys))
      .executes(changeLog(LogAction::Toggle))
      .then(literal("clear").executes(changeLog(LogAction::Clear)))
      .then(argument("option", Kind::StringQuotable).suggests(options).executes(subscribe)
          .then(argument("player", Kind::StringWord).suggests(names).executes(subscribe))));
  d.registerCommand(std::move(root));
}

inline std::string tpsLine(const Context &ctx) {
  const double ms = ctx.averageTickTimeNanos * 1e-6;
  const double target = ctx.ticks ? ctx.ticks->millisecondsPerTick() : 50.0;
  const double period = ctx.ticks && ctx.ticks->isSprinting() ? 0.0 : target;
  const double tps = ctx.ticks && ctx.ticks->isFrozen() ? 0.0 : 1000.0 / std::max(period, ms);
  std::ostringstream out;
  out << std::fixed << std::setprecision(1) << "TPS: " << tps << "  MSPT: " << ms;
  return out.str();
}

inline std::string counterLine(std::size_t i, std::int64_t now) {
  const auto &counter = counters[i];
  std::ostringstream out;
  out << colors[i] << ": ";
  if (!counter.start)
    return out.str() + "-, -/h, - min";
  const auto elapsed = std::max<std::int64_t>(1, now - *counter.start);
  std::int64_t total = 0;
  for (const auto &item : counter.items)
    total += item.second;
  out << total << ", " << total * 72000 / elapsed << "/h, "
      << std::fixed << std::setprecision(1) << elapsed / 1200.0 << " min";
  return out.str();
}

// HUDController.update_hud: combine all lines into one tab footer. Snapshot
// packet counts once across subscribers, only when the logger has an audience.
template <class Dimension, class Caps>
void updateHud(const Context &ctx, Dimension dimension, Caps caps) {
  std::map<World *, std::string> capLines;
  std::string packets;
  forLevels(ctx, {}, [&](World &world) {
    for (auto *entity : world.players()) {
      auto *p = dynamic_cast<ServerPlayer *>(entity);
      if (!p || p->isRemoved())
        continue;
      const auto &sub = subscription(p->username);
      if (sub.empty())
        continue;
      std::string footer;
      auto append = [&](const std::string &line) {
        if (!footer.empty())
          footer += '\n';
        footer += line;
      };
      if (sub.contains("tps"))
        append(tpsLine(ctx));
      if (auto it = sub.find("mobcaps"); it != sub.end()) {
        const auto &id = it->second;
        auto *level = id == "overworld" || id == "nether" || id == "end"
                        ? dimension(ctx, &world, id) : &world;
        if (level) {
          auto [row, fresh] = capLines.try_emplace(level);
          if (fresh)
            row->second = caps(*level);
          append(row->second);
        } else {
          append("--UNAVAILABLE--");
        }
      }
      if (auto it = sub.find("counter"); it != sub.end()) {
        auto *level = dimension(ctx, &world, "overworld");
        const auto now = (level ? level : &world)->gameTime();
        std::istringstream csv(folded(it->second));
        for (std::string color; std::getline(csv, color, ',');)
          for (std::size_t i = 0; i < counters.size(); ++i)
            if (colors[i] == color)
              append(counterLine(i, now));
      }
      if (sub.contains("packets")) {
        if (packets.empty()) {
          const auto in = packetsIn.exchange(0, std::memory_order_relaxed);
          const auto out = packetsOut.exchange(0, std::memory_order_relaxed);
          packets = "I/" + std::to_string(in) + " O/" + std::to_string(out);
        }
        append(packets);
      }
      if (!footer.empty())
        pendingHud[p->username] = std::move(footer);
    }
  });
}
} // namespace tuff::carpet::monitor
