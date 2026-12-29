#include "rules.hpp"
#include "settings_menu.hpp"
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
  menu::Info info;
  bool numeric = false, boolean = false;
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
  using menu::Info;
  auto boolean = [&](std::string name, bool &value, Info info) {
    info.options = {"true", "false"};
    rules.push_back({name, value ? "true" : "false",
      [&value] { return value ? "true" : "false"; },
      [](auto &s) { return s == "true" || s == "false"; },
      [&value](auto &s) { value = s == "true"; }, std::move(info), false, true});
  };
  auto integer = [&](std::string name, int &value, int min, int max, Info info) {
    rules.push_back({name, std::to_string(value), [&value] { return std::to_string(value); },
      [=](auto &s) { int n; return parse(s, n) && n >= min && n <= max; },
      [&value](auto &s) { parse(s, value); }, std::move(info), true});
  };
  auto text = [&](std::string name, std::string &value, Check check, Info info) {
    rules.push_back({name, value, [&value] { return value; }, check,
                     [&value](auto &s) { value = s; }, std::move(info)});
  };
  auto permission = [&](std::string name, std::string &value, std::string command) {
    text(name, value, [](auto &s) {
      return s == "ops" || s == "true" || s == "false" ||
             (s.size() == 1 && s[0] >= '0' && s[0] <= '4');
    }, {"Controls access to /" + command + ". Accepts true, false, ops or a permission level from 0 to 4.",
        {"command"}, {"true", "false", "ops", "0", "1", "2", "3", "4"}});
  };
  text("carpetCommandPermissionLevel", carpetCommandPermissionLevel,
       [](auto &s) { return s == "ops" || s == "2" || s == "4"; },
       {"Sets the permission needed for /carpet. Only level 4 can change this rule.",
        {"creative"}, {"ops", "2", "4"}});
  permission("commandPlayer", commandPlayer, "player");
  permission("commandTick", commandTick, "tick");
  permission("commandLog", commandLog, "log");
  permission("commandProfile", commandProfile, "profile");
  permission("commandSpawn", commandSpawn, "spawn");
  permission("commandInfo", commandInfo, "info");
  permission("commandDistance", commandDistance, "distance");
  permission("commandPerimeterInfo", commandPerimeterInfo, "perimeterinfo");
  text("customMOTD", customMOTD, [](auto &s) { return s.size() <= 256; },
       {"Overrides the multiplayer server description. Use _ to restore the startup message.",
        {"creative"}, {"_"}});
  text("defaultLoggers", defaultLoggers, [](auto &s) {
    return s == "none" || s == "tps" || s == "mobcaps" ||
           s == "tps,mobcaps" || s == "mobcaps,tps";
  }, {"Selects the loggers enabled for new players.", {"creative", "survival"},
      {"none", "tps", "mobcaps", "mobcaps,tps"}});
  integer("pushLimit", pushLimit, 1, 1024,
          {"Maximum number of blocks a piston can move (1-1024).", {"creative"}, {"10", "12", "14", "100"}});
  integer("railPowerLimit", railPowerLimit, 1, 1024,
          {"Sets the powered rail signal range (1-1024).", {"creative"}, {"9", "15", "30"}});
  integer("quasiConnectivity", quasiConnectivity, 0, 383,
          {"How far pistons, dispensers and droppers check for power above them (0-383).",
           {"creative"}, {"0", "1", "2"}});
  integer("forceloadLimit", forceloadLimit, 1, 20000000,
          {"Maximum chunks selected by one /forceload command.", {"creative"}, {"256"}});
  integer("structureBlockLimit", structureBlockLimit, 48, 127,
          {"Maximum structure block size per axis (48-127).", {"creative"}, {"48", "96", "127"}});
  text("structureBlockIgnored", structureBlockIgnored,
       [](auto &s) { return findBlockByName(s) != nullptr; },
       {"Skips this block when saving a structure.", {"creative"}, {"minecraft:structure_void", "minecraft:air"}});
  boolean("renewableSponges", renewableSponges,
          {"Lightning turns guardians into elder guardians.", {"feature"}});
  boolean("renewableBlackstone", renewableBlackstone,
          {"Lava can form blackstone next to blue ice.", {"feature"}});
  boolean("renewableDeepslate", renewableDeepslate,
          {"Flowing lava and water can generate deepslate below Y=0.", {"feature"}});
  boolean("silverFishDropGravel", silverFishDropGravel,
          {"Infested blocks drop gravel when silverfish emerge.", {"feature"}});
  boolean("desertShrubs", desertShrubs,
          {"Saplings in dry deserts can turn into dead bushes.", {"feature"}});
  boolean("moreBlueSkulls", moreBlueSkulls,
          {"Increases the chance of blue wither skulls.", {"creative"}});
  boolean("lightningKillsDropsFix", lightningKillsDropsFix,
          {"Protects fresh item drops from lightning damage.", {"bugfix"}});
  boolean("missingTools", missingTools,
          {"Pickaxes break glass faster.", {"survival"}});
  integer("maxEntityCollisions", maxEntityCollisions, 0, std::numeric_limits<int>::max(),
          {"Limits push targets per living entity. Zero keeps the normal behavior.",
           {"optimization"}, {"0", "1", "20"}});
  text("stackableShulkerBoxes", stackableShulkerBoxes, [](auto &s) {
    int count;
    return s == "true" || s == "false" || (parse(s, count) && count >= 2 && count <= 64);
  }, {"Empty shulker boxes can stack up to 64 or a chosen limit (2-64).",
      {"survival", "feature"}, {"false", "true", "16"}});
  text("thickFungusGrowth", thickFungusGrowth, [](auto &s) {
    return s == "false" || s == "all" || s == "random";
  }, {"Bone meal can grow huge fungi with a 3x3 stem.", {"survival", "feature"}, {"false", "all", "random"}});
  boolean("fillUpdates", fillUpdates,
          {"Controls block updates from /fill, /clone and /setblock.", {"creative"}});
  boolean("interactionUpdates", interactionUpdates,
          {"Controls block updates when players place or break blocks.", {"creative"}});
  boolean("flippinCactus", flippinCactus,
          {"Use a cactus to rotate blocks.", {"creative", "survival", "feature"}});
  boolean("carpets", carpets, {"Use colored carpets to trigger Carpet actions.", {"survival"}});
  boolean("allowListingFakePlayers", allowListingFakePlayers,
          {"Includes fake players in the multiplayer player count.", {"command"}});
  boolean("movableAmethyst", movableAmethyst,
          {"Pistons move budding amethyst and Silk Touch can harvest it.", {"feature"}});
  boolean("hopperCounters", hopperCounters,
          {"Hoppers pointing into wool count items by color. Check totals with /counter.",
           {"command", "creative", "feature"}});
  boolean("xpNoCooldown", xpNoCooldown, {"Removes the XP pickup cooldown.", {"creative"}});
  boolean("tntDoNotUpdate", tntDoNotUpdate,
          {"Allows placing TNT next to power without priming it.", {"creative", "tnt"}});
  boolean("tntPrimerMomentumRemoved", tntPrimerMomentumRemoved,
          {"Removes the random horizontal impulse from primed TNT.", {"creative", "tnt"}});
  boolean("explosionNoBlockDamage", explosionNoBlockDamage,
          {"Prevents explosions from destroying blocks.", {"creative", "tnt"}});
  rules.push_back({"hardcodeTNTangle", "-1", [] {
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof(buffer), hardcodeTNTangle);
    return std::string(buffer, result.ptr);
  }, [](auto &s) {
    double a;
    return parse(s, a) && (a == -1 || (a >= 0 && a < 2 * std::numbers::pi));
  }, [](auto &s) { parse(s, hardcodeTNTangle); },
     {"Fixes the horizontal TNT launch angle in radians. Use -1 to restore random angles.",
      {"tnt"}, {"-1", "0"}}, true});
  std::ranges::sort(rules, {}, &Rule::key);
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

bool editable(const Source &src, const Rule &rule) {
  return !locked && (rule.key != "carpetCommandPermissionLevel" || src.permissionLevel >= 4);
}

enum class Operation { Runtime, Save, Remove };
int change(const Context &ctx, Source &src, const Args &args, const Rule &rule, Operation op) {
  if (!args.has("value") && op == Operation::Runtime) {
    menu::detail(src, rule, editable(src, rule));
    return 1;
  }
  if (!editable(src, rule))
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
  menu::Line feedback;
  feedback.add(rule.key + " " + rule.read());
  // ExtraCodecs.CHAT_STRING rejects section signs and control characters.
  if (op == Operation::Runtime && !path.empty() && value.find("\xc2\xa7") == std::string::npos &&
      std::ranges::none_of(value, [](unsigned char c) { return c < 32 || c == 127; }))
    feedback.add(", ").add("[Change permanently?]", "aqua")
        .link("setDefault " + rule.key + " " + rule.read(),
              "click to keep the settings in carpet.conf to save across restarts", true, "white");
  else if (op == Operation::Save)
    feedback.add(" (saved to carpet.conf)", "gray");
  else if (op == Operation::Remove)
    feedback.add(" (removed from carpet.conf)", "gray");
  feedback.send(src);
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
  std::set<std::string> tags;
  for (const auto &rule : registry())
    tags.insert(rule.info.tags.begin(), rule.info.tags.end());
  std::vector<std::string> categories(tags.begin(), tags.end());
  enum class Page { Home, All, Saved, Search };
  auto list = [categories](Page page) {
    return [page, categories](const Context &, Source &src, const Args &args) {
      std::string query, title;
      switch (page) {
      case Page::Home: title = "Current Carpet Mod settings:"; break;
      case Page::All: title = "All Carpet Mod settings:"; break;
      case Page::Saved: title = "Current Carpet Mod Startup Settings from carpet.conf:"; break;
      case Page::Search:
        query = args.getString("tag");
        title = "Carpet Mod settings matching \"" + menu::display(query) + "\":";
        break;
      }
      menu::Line{}.add(title, "white", true).send(src);
      for (const auto &rule : registry()) {
        if ((page == Page::Home && rule.read() == rule.initial) ||
            (page == Page::Saved && !defaults.contains(rule.key)) ||
            (page == Page::Search && !menu::matches(rule, query)))
          continue;
        const bool saved = page == Page::Saved;
        menu::row(src, rule, saved ? defaults.at(rule.key) : rule.read(),
                  !saved && editable(src, rule));
      }
      if (page == Page::Home) {
        menu::Line{}.add("Carpet Mod version: " TUFF_CARPET_VERSION " (TUFF)", "gray").send(src);
        menu::categories(src, categories, true);
      }
      return 1;
    };
  };
  root.executes(list(Page::Home)).then(literal("list").executes(list(Page::All))
      .then(literal("defaults").executes(list(Page::Saved)))
      .then(argument("tag", Kind::StringWord).suggests(categories).executes(list(Page::Search))));
  auto set = literal("setDefault"), remove = literal("removeDefault");
  for (const Rule &r : registry()) {
    auto apply = [&r](Operation op) {
      return [&r, op](const Context &ctx, Source &src, const Args &args) {
        return change(ctx, src, args, r, op);
      };
    };
    auto input = [&]() {
      auto arg = argument("value", Kind::StringGreedy);
      arg.suggests(r.info.options);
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
