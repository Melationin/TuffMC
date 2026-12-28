#include "rules.hpp"
#include "common.hpp"
#include "state.hpp"
#include "redstone.hpp"
#include "monitor.hpp"
#include "tools.hpp"
#include "building.hpp"
#include "gameplay.hpp"
#include <tuff/world/block/entity/containers.hpp>
#include <charconv>
#include <fstream>
#include <iostream>
#include <numbers>
#include <sstream>

namespace tuff::carpet {
namespace {
using namespace std::string_literals;
using Check = std::function<bool(const std::string &)>;
struct Rule {
  std::string key, initial;
  std::function<std::string()> read;
  Check valid;
  std::function<void(const std::string &)> write;
};
std::filesystem::path path;
bool locked = false;
std::map<std::string, std::string> defaults;
std::vector<std::string> extra;

template <class T> bool parse(const std::string &s, T &value) {
  auto end = s.data() + s.size();
  auto [last, code] = std::from_chars(s.data(), end, value);
  return code == std::errc{} && last == end;
}

std::vector<Rule> describe() {
  std::vector<Rule> rules;
  auto boolean = [&](std::string name, bool &value) {
    rules.push_back({name, value ? "true" : "false",
      [&value] { return value ? "true" : "false"; },
      [](auto &s) { return s == "true" || s == "false"; },
      [&value](auto &s) { value = s == "true"; }});
  };
  auto integer = [&](std::string name, int &value, int min, int max) {
    rules.push_back({name, std::to_string(value), [&value] { return std::to_string(value); },
      [=](auto &s) { int n; return parse(s, n) && n >= min && n <= max; },
      [&value](auto &s) { parse(s, value); }});
  };
  auto text = [&](std::string name, std::string &value, Check check) {
    rules.push_back({name, value, [&value] { return value; }, check,
                     [&value](auto &s) { value = s; }});
  };
  auto permission = [&](std::string name, std::string &value) {
    text(name, value, [](auto &s) {
      return s == "ops" || s == "true" || s == "false" ||
             (s.size() == 1 && s[0] >= '0' && s[0] <= '4');
    });
  };
  text("carpetCommandPermissionLevel", carpetCommandPermissionLevel,
       [](auto &s) { return s == "ops" || s == "2" || s == "4"; });
  permission("commandPlayer", commandPlayer);
  permission("commandTick", commandTick);
  permission("commandLog", commandLog);
  permission("commandProfile", commandProfile);
  permission("commandSpawn", commandSpawn);
  permission("commandInfo", commandInfo);
  permission("commandDistance", commandDistance);
  permission("commandPerimeterInfo", commandPerimeterInfo);
  text("customMOTD", customMOTD, [](auto &s) { return s.size() <= 256; });
  text("defaultLoggers", defaultLoggers, [](auto &s) {
    return s == "none" || s == "tps" || s == "mobcaps" ||
           s == "tps,mobcaps" || s == "mobcaps,tps";
  });
  integer("pushLimit", pushLimit, 1, 1024);
  integer("railPowerLimit", railPowerLimit, 1, 1024);
  integer("quasiConnectivity", quasiConnectivity, 0, 383);
  integer("forceloadLimit", forceloadLimit, 1, 20000000);
  integer("structureBlockLimit", structureBlockLimit, 48, 127);
  text("structureBlockIgnored", structureBlockIgnored,
       [](auto &s) { return findBlockByName(s) != nullptr; });
  boolean("renewableSponges", renewableSponges);
  boolean("renewableBlackstone", renewableBlackstone);
  boolean("renewableDeepslate", renewableDeepslate);
  boolean("silverFishDropGravel", silverFishDropGravel);
  boolean("desertShrubs", desertShrubs);
  boolean("moreBlueSkulls", moreBlueSkulls);
  boolean("lightningKillsDropsFix", lightningKillsDropsFix);
  boolean("missingTools", missingTools);
  integer("maxEntityCollisions", maxEntityCollisions, 0, std::numeric_limits<int>::max());
  text("stackableShulkerBoxes", stackableShulkerBoxes, [](auto &s) {
    int count;
    return s == "true" || s == "false" || (parse(s, count) && count >= 2 && count <= 64);
  });
  text("thickFungusGrowth", thickFungusGrowth, [](auto &s) {
    return s == "false" || s == "all" || s == "random";
  });
  boolean("fillUpdates", fillUpdates);
  boolean("interactionUpdates", interactionUpdates);
  boolean("flippinCactus", flippinCactus);
  boolean("carpets", carpets);
  boolean("allowListingFakePlayers", allowListingFakePlayers);
  boolean("movableAmethyst", movableAmethyst);
  boolean("hopperCounters", hopperCounters);
  boolean("xpNoCooldown", xpNoCooldown);
  boolean("tntDoNotUpdate", tntDoNotUpdate);
  boolean("tntPrimerMomentumRemoved", tntPrimerMomentumRemoved);
  boolean("explosionNoBlockDamage", explosionNoBlockDamage);
  rules.push_back({"hardcodeTNTangle", "-1", [] {
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), hardcodeTNTangle);
    return std::string(buffer, result.ptr);
  }, [](auto &s) {
    double a;
    return parse(s, a) && (a == -1 || (a >= 0 && a < 2 * std::numbers::pi));
  }, [](auto &s) { parse(s, hardcodeTNTangle); }});
  return rules;
}

const auto &registry() {
  static const auto rules = describe();
  return rules;
}

bool persist(std::map<std::string, std::string> next) {
  if (path.empty() || locked)
    return false;
  auto tmp = path;
  tmp += ".tuff.tmp";
  std::ofstream out(tmp);
  for (const auto &line : extra)
    out << line << '\n';
  for (const auto &[key, value] : next)
    out << key << " " << value << '\n';
  out.close();
  if (!out)
    return false;
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec)
    return false;
  defaults.swap(next);
  return true;
}

enum class Operation { Runtime, Save, Remove };
int change(const Context &ctx, Source &src, const Args &args, const Rule &rule, Operation op) {
  if (!args.has("value") && op == Operation::Runtime) {
    src.success(rule.key + " " + rule.read());
    return 1;
  }
  if (locked || (rule.key == "carpetCommandPermissionLevel" && src.permissionLevel < 4))
    return fail(src, "Carpet settings locked or insufficient permission");
  auto value = op == Operation::Remove ? rule.initial : args.getString("value");
  if (value.empty() || value.find_first_of("\r\n") != std::string::npos || !rule.valid(value))
    return fail(src, "Invalid value for " + rule.key);
  if (op != Operation::Runtime) {
    auto next = defaults;
    if (op == Operation::Save)
      next[rule.key] = value;
    else
      next.erase(rule.key);
    if (!persist(std::move(next)))
      return fail(src, "Cannot save carpet.conf (requires writable managed world)");
  }
  const bool wake = !hopperCounters && rule.key == "hopperCounters" && value == "true";
  rule.write(value);
  if (wake)
    forLevels(ctx, src, [](World &world) {
      for (auto &[_, slot] : world.blockEntityTickers().containerTickerSlots)
        if (slot && !slot->removed && slot->sleepMode == ContainerSleepMode::SleepIndefinite)
          if (auto hopper = blockEntityCast<HopperBlockEntity>(slot->entity))
            hopper->wake(world);
    });
  src.success(rule.key + " " + rule.read());
  return 1;
}
} // namespace

void loadSettings(const std::filesystem::path &dir, const Context &, bool readOnly) {
  path = dir.empty() || readOnly ? std::filesystem::path{} : dir / "carpet.conf";
  locked = false;
  defaults.clear();
  extra.clear();
  for (auto &r : registry())
    r.write(r.initial);
  if (dir.empty())
    return;
  std::ifstream file(dir / "carpet.conf");
  if (!file && std::filesystem::exists(dir / "carpet.conf"))
    locked = true;
  for (std::string line; std::getline(file, line);) {
    if (line.ends_with('\r'))
      line.pop_back();
    std::istringstream input(line);
    std::string key, value;
    input >> key;
    if (key == "locked") {
      locked = true;
      continue;
    }
    std::getline(input >> std::ws, value);
    const auto &rules = registry();
    auto it = std::find_if(rules.begin(), rules.end(), [&](auto &r) { return r.key == key; });
    if (it == rules.end() || value.empty() || !it->valid(value)) {
      if (!key.empty() && !key.starts_with('#'))
        std::cerr << "Ignoring invalid or unsupported carpet.conf rule " << key << '\n';
      extra.push_back(line);
      continue;
    }
    it->write(value);
    defaults[key] = value;
  }
  if (file.bad())
    locked = true;
}

void installSettings(Dispatcher &dispatcher) {
  auto root = literal("carpet");
  root.require([](const Source &src) { return enabled(carpetCommandPermissionLevel, src); });
  auto list = [](bool saved) {
    return [saved](const Context &, Source &src, const Args &) {
      std::string line = "TUFF Carpet";
      for (auto &rule : registry()) {
        if (saved && !defaults.contains(rule.key))
          continue;
        if (line.size() > 160) {
          src.success(line);
          line.clear();
        }
        line += " " + rule.key + "=" + (saved ? defaults.at(rule.key) : rule.read());
      }
      src.success(line);
      return 1;
    };
  };
  root.executes(list(false)).then(literal("list").executes(list(false))
      .then(literal("defaults").executes(list(true))));
  auto set = literal("setDefault"), remove = literal("removeDefault");
  for (const Rule &r : registry()) {
    auto apply = [&r](Operation op) {
      return [&r, op](const Context &ctx, Source &src, const Args &args) {
        return change(ctx, src, args, r, op);
      };
    };
    auto input = [&]() {
      auto arg = argument("value", Kind::StringGreedy);
      if (r.initial == "true" || r.initial == "false")
        arg.suggests({"true", "false"});
      return arg;
    };
    root.then(literal(r.key).executes(apply(Operation::Runtime))
        .then(input().executes(apply(Operation::Runtime))));
    set.then(literal(r.key).then(input().executes(apply(Operation::Save))));
    remove.then(literal(r.key).executes(apply(Operation::Remove)));
  }
  root.then(std::move(set)).then(std::move(remove));
  dispatcher.registerCommand(std::move(root));
}
} // namespace tuff::carpet
