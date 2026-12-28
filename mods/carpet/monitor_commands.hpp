#pragma once
#include <iostream>
#include "common.hpp"
#include "monitor.hpp"
#include "rules.hpp"
#include <tuff/world/entity/mob_base.hpp>
#include <tuff/world/entity/player.hpp>
#include <tuff/world/level/world_diagnostics.hpp>
#include <algorithm>
#include <iomanip>
#include <sstream>

namespace tuff::carpet {
namespace monitor {
struct Subscription {
  bool tps = false;
  std::string caps;
};

struct Profile {
  int requested = 0;
  bool entities = false;
  std::string recipient;
  std::vector<double> samples;
  std::map<std::string, std::uint64_t> counts;
  std::vector<std::string> report;
};

inline Profile profile;
inline std::map<std::string, Subscription> subscriptions;
inline std::map<std::string, NaturalSpawnStats> tracking;
inline std::size_t ringIndex = 0;

inline std::string decimal(double n) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(3) << n;
  return out.str();
}

inline Subscription &subscription(const std::string &name) {
  auto [it, fresh] = subscriptions.try_emplace(name);
  if (fresh) {
    std::istringstream csv(defaultLoggers);
    for (std::string key; std::getline(csv, key, ',');) {
      if (key == "tps")
        it->second.tps = true;
      if (key == "mobcaps")
        it->second.caps = "dynamic";
    }
  }
  return it->second;
}

inline World *dimension(const Context &ctx, World *local, std::string id) {
  if (id == "dynamic")
    return local;
  if (id == "nether")
    id = "the_nether";
  if (id == "end")
    id = "the_end";
  id = normalizeDimensionId(id);
  if (local && local->dimensionId() == id)
    return local;
  if (ctx.worlds)
    if (auto *level = ctx.worlds->find(id))
      return level->world.get();
  return nullptr;
}

// Match worldgen::createStateInto, without building biome charges or local caps.
inline bool counted(Entity &e, World &world) {
  if (auto *mob = dynamic_cast<Mob *>(&e))
    if (mob->isPersistenceRequired() || mob->requiresCustomPersistence())
      return false;
  const Pos p = e.blockPosition();
  return world.isChunkLoaded(p.x >> 4, p.z >> 4);
}

inline std::string mobcaps(World &world) {
  std::array<int, kMobCategoryCount> counts{};
  for (const auto &e : world.entities)
    if (e && !e->isRemoved() && e->type().category != MobCategory::Misc &&
        counted(*e, world))
      ++counts[mobCategoryIndex(e->type().category)];
  int chunks = world.spawnableChunkCount();
  std::ostringstream out;
  out << "Mobcaps " << world.dimensionId() << " chunks=" << chunks;
  for (auto category : kMobCategories) {
    if (category == MobCategory::Misc)
      continue;
    const auto &info = mobCategorySettings(category);
    out << " " << info.name << "=" << counts[mobCategoryIndex(category)]
        << "/" << info.maxInstancesPerChunk * chunks / kMobSpawnMagicNumber;
  }
  return out.str();
}

inline int logCommand(Source &src, std::string key, std::string option = {}) {
  auto *player = dynamic_cast<ServerPlayer *>(src.entity);
  if (!player)
    return fail(src, "Log subscriptions require a player");
  auto &sub = subscription(player->username);
  if (key == "clear")
    sub = {};
  if (key == "tps")
    sub.tps = option.empty() && !sub.tps;
  if (key == "mobcaps") {
    if (option.empty())
      sub.caps = sub.caps.empty() ? "dynamic" : "";
    else
      sub.caps = option == "clear" ? "" : option;
  }
  src.success(std::string("Log tps=") + (sub.tps ? "on" : "off") +
              " mobcaps=" + (sub.caps.empty() ? "off" : sub.caps));
  return 1;
}

inline int showCaps(const Context &ctx, Source &src, const Args &args) {
  auto *world = dimension(ctx, src.world ? src.world : ctx.world,
                          args.has("dimension") ? args.getString("dimension") : "dynamic");
  if (!world)
    return fail(src, "Dimension unavailable");
  src.success(mobcaps(*world));
  return 1;
}

inline int listEntities(Source &src, World *world, const Args &args, bool all) {
  const auto category = mobCategoryFromName(args.getString("category"));
  if (!world || !category || *category == MobCategory::Misc)
    return fail(src, "Expected a spawning category and a loaded world");
  std::map<std::string, int> types;
  int count = 0;
  for (const auto &e : world->entities)
    if (e && !e->isRemoved() && e->type().category == *category &&
        (all || counted(*e, *world))) {
      ++types[e->typeName()];
      ++count;
    }
  src.success(world->dimensionId() + " " + args.getString("category") +
              (all ? " all=" : " counted=") + std::to_string(count));
  for (auto &[name, n] : types)
    src.success(name + " x " + std::to_string(n));
  return 1;
}

inline int track(const Context &ctx, Source &src, bool start, bool stop) {
  if (start && !tracking.empty())
    return fail(src, "Spawn tracking already active");
  if (!start && tracking.empty())
    return fail(src, "Start with /spawn tracking start");
  bool found = false;
  forLevels(ctx, src, [&](World &w) {
    const auto &s = w.diagnostics().naturalSpawnStats;
    const auto &id = w.dimensionId();
    if (start) {
      tracking[id] = s;
      found = true;
      return;
    }
    auto it = tracking.find(id);
    if (it == tracking.end())
      return;
    found = true;
    const auto &b = it->second;
    if (s.ticks < b.ticks || s.spawned < b.spawned || s.chunksSpawned < b.chunksSpawned ||
        s.stateBuilds < b.stateBuilds || s.skippedDisabled < b.skippedDisabled ||
        s.skippedNoPlayers < b.skippedNoPlayers || s.skippedNoRegistries < b.skippedNoRegistries ||
        std::mismatch(s.categorySpawns.begin(), s.categorySpawns.end(),
                      b.categorySpawns.begin(), std::greater_equal<>{}).first != s.categorySpawns.end()) {
      src.success(id + " diagnostics reset; restart tracking");
      return;
    }
    const auto ticks = s.ticks - b.ticks;
    const auto total = s.spawned - b.spawned;
    std::ostringstream out;
    out << id << " natural ticks=" << ticks << " spawned=" << total
        << " states=" << s.stateBuilds - b.stateBuilds
        << " chunk passes=" << s.chunksSpawned - b.chunksSpawned
        << " skipped(disabled/noPlayers/noRegistries)="
        << s.skippedDisabled - b.skippedDisabled << "/"
        << s.skippedNoPlayers - b.skippedNoPlayers << "/"
        << s.skippedNoRegistries - b.skippedNoRegistries;
    if (ticks)
      out << " per 72000 ticks=" << decimal(72000.0 * total / ticks);
    src.success(out.str());
    for (auto category : kMobCategories) {
      auto i = mobCategoryIndex(category);
      if (s.categorySpawns[i] > b.categorySpawns[i])
        src.success(std::string(mobCategoryName(category)) + " +" +
                    std::to_string(s.categorySpawns[i] - b.categorySpawns[i]));
    }
  });
  if (stop)
    tracking.clear();
  if (!found)
    return fail(src, "No matching loaded dimension");
  if (start || stop)
    src.success(start ? "Spawn tracking started" : "Spawn tracking stopped");
  return 1;
}

inline int beginProfile(Source &src, const Args &args, bool entities) {
  if (profile.requested)
    return fail(src, "Profile already running");
  profile = {};
  profile.requested = args.has("ticks") ? args.getInt("ticks") : 100;
  profile.entities = entities;
  if (auto *player = dynamic_cast<ServerPlayer *>(src.entity))
    profile.recipient = player->username;
  profile.samples.reserve(profile.requested);
  src.success("Profiling next " + std::to_string(profile.requested) +
              " full ticks. Use /profile report for results");
  return 1;
}

inline void finishProfile() {
  measuring = false;
  auto &v = profile.samples;
  std::sort(v.begin(), v.end());
  double sum = 0;
  int slow = 0;
  for (double ms : v) {
    sum += ms;
    slow += ms > 50;
  }
  const int n = profile.requested;
  auto &lines = profile.report;
  lines.push_back("Profile " + std::to_string(n) + " ticks MSPT=" +
                  decimal(sum / n) + " p95=" + decimal(v[(95*n-1)/100]) +
                  " max=" + decimal(v.back()) + " >50ms=" + std::to_string(slow));
  std::string phases = "All dimensions ms/tick";
  constexpr std::array names{"blocks", "fluids", "chunks", "entities", "blockEntities"};
  for (std::size_t i = 0; i < names.size(); ++i)
    phases += std::string(" ") + names[i] + "=" + decimal(phaseMs[i] / n);
  lines.push_back(phases);
  if (profile.entities) {
    std::vector<std::pair<std::uint64_t, std::string>> top;
    for (const auto &[name, count] : profile.counts)
      top.emplace_back(count, name);
    std::sort(top.rbegin(), top.rend());
    lines.push_back("Mean loaded entities per tick (top 10 by count)");
    for (std::size_t i = 0; i < std::min<std::size_t>(10, top.size()); ++i)
      lines.push_back(top[i].second + " " + decimal(double(top[i].first) / n));
  }
  profile.requested = 0;
}
} // namespace monitor

inline void installMonitor(Dispatcher &d) {
  using namespace monitor;
  auto log = literal("log");
  log.require([](const Source &s) { return enabled(commandLog, s); })
      .executes([](const Context &, Source &s, const Args &) { return logCommand(s, ""); });
  for (std::string key : {"clear", "tps", "mobcaps"}) {
    auto node = literal(key);
    node.executes([key](const Context &, Source &s, const Args &) { return logCommand(s, key); });
    if (key != "clear")
      node.then(literal("clear").executes([key](const Context &, Source &s, const Args &) {
        return logCommand(s, key, "clear");
      }));
    if (key == "mobcaps")
      for (std::string dim : {"dynamic", "overworld", "nether", "end"})
        node.then(literal(dim).executes([dim](const Context &, Source &s, const Args &) {
          return logCommand(s, "mobcaps", dim);
        }));
    log.then(std::move(node));
  }
  d.registerCommand(std::move(log));
  auto prof = literal("profile");
  prof.require([](const Source &s) { return enabled(commandProfile, s); });
  for (bool entities : {false, true}) {
    auto run = [entities](const Context &, Source &s, const Args &a) { return beginProfile(s, a, entities); };
    prof.then(literal(entities ? "entities" : "health").executes(run)
        .then(argument("ticks", Kind::Integer).bounds(20, 24000).executes(run)));
  }
  prof.then(literal("report").executes([](const Context &, Source &s, const Args &) {
    if (profile.report.empty())
      return fail(s, "No completed profile");
    for (auto &line : profile.report)
      s.success(line);
    return 1;
  }));
  d.registerCommand(std::move(prof));
  auto sp = literal("spawn");
  sp.require([](const Source &s) { return enabled(commandSpawn, s); });
  sp.then(literal("mobcaps").executes(showCaps)
      .then(argument("dimension", Kind::StringWord).executes(showCaps)));
  auto trackingCommand = [](bool start, bool stop) {
    return [=](const Context &c, Source &s, const Args &) { return track(c, s, start, stop); };
  };
  sp.then(literal("tracking").executes(trackingCommand(false, false))
      .then(literal("start").executes(trackingCommand(true, false)))
      .then(literal("stop").executes(trackingCommand(false, true))));
  auto list = [](bool all) {
    return [all](const Context &c, Source &s, const Args &a) {
      return listEntities(s, s.world ? s.world : c.world, a, all);
    };
  };
  sp.then(literal("entities").then(argument("category", Kind::StringWord).executes(list(false))
      .then(literal("all").executes(list(true)))));
  d.registerCommand(std::move(sp));
}

void monitorTick(const Context &ctx,
                 const std::function<void(std::string_view, std::string_view)> &send) {
  using namespace monitor;
  // server_main records sample 1 in slot 1 and wraps after slot 99.
  ringIndex = (ringIndex + 1) % ctx.tickTimes.size();
  Source src;
  if (profile.requested && !measuring) {
    phaseMs.fill(0);
    measuring = true;
  } else if (measuring) {
    profile.samples.push_back(ctx.tickTimes[ringIndex] * 1e-6);
    if (profile.entities)
      forLevels(ctx, src, [&](World &w) {
        for (auto &e : w.entities)
          if (e && !e->isRemoved())
            ++profile.counts[e->typeName()];
      });
    if (int(profile.samples.size()) >= profile.requested) {
      finishProfile();
      for (const auto &line : profile.report)
        if (!profile.recipient.empty())
          send(profile.recipient, line);
        else
          std::cout << line << std::endl;
    }
  }
  if (ringIndex % 20 != 0)
    return;
  forLevels(ctx, src, [&](World &w) {
    for (auto *e : w.players()) {
      auto *p = dynamic_cast<ServerPlayer *>(e);
      if (!p || p->isRemoved())
        continue;
      auto &sub = subscription(p->username);
      if (sub.tps) {
        double ms = ctx.averageTickTimeNanos * 1e-6;
        double target = ctx.ticks ? ctx.ticks->tickrate() : 20;
        send(p->username, "TPS " + decimal(std::min(target, 1000 / std::max(0.001, ms))) +
                              " MSPT " + decimal(ms));
      }
      if (!sub.caps.empty())
        if (auto *dim = dimension(ctx, &w, sub.caps))
          send(p->username, mobcaps(*dim));
    }
  });
}
} // namespace tuff::carpet
