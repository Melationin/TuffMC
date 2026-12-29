#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "rules.hpp"
#include "settings_menu.hpp"
#include "extra_rules.hpp"
#include "rotation.hpp"
#include "mechanisms.hpp"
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
namespace menu {
using Translations = std::map<std::string_view, std::string_view>;
static const std::map<std::string_view, Translations> languages{
#include "carpet_translations.inc"
};
std::string translate(const std::string &key, const std::string &fallback) {
  for (std::string_view code : {std::string_view(language), std::string_view("en_us")}) {
    const auto &table = languages.at(code);
    if (auto it = table.find(key); it != table.end())
      return std::string(it->second);
  }
  return fallback;
}

std::string label(std::string_view key, std::string first, std::string second) {
  auto text = translate("carpet.settings.command." + std::string(key), std::string(key));
  size_t start = 0;
  for (auto *arg : {&first, &second}) {
    auto pos = text.find("%s", start);
    if (pos == std::string::npos)
      break;
    text.replace(pos, 2, *arg);
    start = pos + arg->size();
  }
  return text;
}
} // namespace menu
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
  mutable std::uint64_t revision = 1;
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
  text("language", menu::language, [](const auto &s) { return menu::languages.contains(s); },
       {"Sets the language for Carpet.", {"feature"}, {"en_us", "fr_fr", "es_ar", "pt_br", "zh_cn", "zh_tw"}});
  text("carpetCommandPermissionLevel", carpetCommandPermissionLevel,
       [](auto &s) { return s == "ops" || s == "2" || s == "4"; },
       {"Sets the permission needed for /carpet. Only level 4 can change this rule.",
        {"creative"}, {"ops", "2", "4"}});
  permission("commandPlayer", commandPlayer, "player");
  permission("commandDraw", commandDraw, "draw");
  permission("commandTrackAI", commandTrackAI, "track");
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
    return !s.empty() && s.size() <= 1024;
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
  integer("viewDistance", viewDistance, 0, 32,
          {"Change the server view distance. Values below 2 restore startup settings.", {"creative"}, {"0", "12", "16", "32"}});
  integer("simulationDistance", simulationDistance, 0, 32,
          {"Change the simulation distance. Values below 2 restore startup settings.", {"creative"}, {"0", "12", "16", "32"}});
  boolean("creativeNoClip", creativeNoClip,
          {"Phase through blocks in creative flight. Requires Carpet on the client as well.", {"creative", "client"}});
  boolean("cleanLogs", cleanLogs,
          {"Log named entity deaths only when death messages are enabled.", {"survival", "client"}});
  boolean("placementRotationFix", placementRotationFix,
          {"Use current rotation for directional placement during fast turns.", {"bugfix"}});
  boolean("antiCheatDisabled", antiCheatDisabled,
          {"Relax flight, vehicle and interaction checks, including reach up to 32 blocks.", {"creative", "survival"}});
  integer("updateSuppressionBlock", updateSuppressionBlock, -1, std::numeric_limits<int>::max(),
          {"Set remaining neighbor updates when an activator rail above a barrier turns off.", {"creative"}, {"-1", "0", "10", "50"}});
  text("chainStone", chainStone, [](const auto &s) {
    return s == "true" || s == "false" || s == "stick_to_all";
  }, {"Let chains stick along their axis.", {"experimental", "feature"}, {"true", "false", "stick_to_all"}});
  text("renewableCoral", renewableCoral, [](const auto &s) {
    return s == "true" || s == "false" || s == "expanded";
  }, {"Grow coral structures with bone meal. Expanded includes coral fans.", {"feature"}, {"false", "true", "expanded"}});
  boolean("superSecretSetting", superSecretSetting,
          {"Suppress Carpet rule updates after the initial client handshake.", {"experimental"}});
  boolean("huskSpawningInTemples", huskSpawningInTemples,
          {"Spawn husks in desert pyramids, even under cover.", {"feature"}});
  boolean("shulkerSpawningInEndCities", shulkerSpawningInEndCities,
          {"Allow shulkers to respawn in End city pieces.", {"feature"}});
  boolean("piglinsSpawningInBastions", piglinsSpawningInBastions,
          {"Spawn piglins, brutes and hoglins in bastion pieces.", {"feature"}});
  boolean("summonNaturalLightning", summonNaturalLightning,
          {"Allow summoned lightning to create skeleton horse traps.", {"creative"}});
  integer("pingPlayerListLimit", pingPlayerListLimit, 0, std::numeric_limits<int>::max(),
          {"Maximum player names shown in the multiplayer server list.", {"creative"}, {"0", "12", "20", "40"}});
  boolean("creativePlayersLoadChunks", creativePlayersLoadChunks,
          {"Let creative players provide chunk tickets.", {"creative", "feature"}});
  boolean("rotatorBlock", rotatorBlock,
          {"Dispensers rotate blocks using a cactus.", {"feature", "dispenser"}});
  boolean("liquidDamageDisabled", liquidDamageDisabled,
          {"Stops flowing liquids from breaking blocks.", {"creative"}});
  boolean("xpFromExplosions", xpFromExplosions,
          {"Allow blocks destroyed by explosions to drop XP.", {"survival", "feature"}});
  boolean("mergeTNT", mergeTNT,
          {"Combine stationary TNT with equal positions and fuses after motion, preserving explosions.", {"tnt"}});
  integer("sculkSensorRange", sculkSensorRange, 1, 1024,
          {"Listener radius of regular sculk sensors. Calibrated sensors retain radius 16.", {"creative"}, {"8", "16", "32"}});
  static bool fogOff = false, smoothClientAnimations = true;
  static int outlineDistance = 96;
  static std::string flySpeed = "1.0", flyDrag = "0.09";
  boolean("fogOff", fogOff, {"Remove Nether and End fog on Carpet clients.", {"client"}});
  boolean("smoothClientAnimations", smoothClientAnimations,
          {"Carpet client setting for low-TPS animations in singleplayer.", {"creative", "survival", "client"}});
  integer("structureBlockOutlineDistance", outlineDistance, 0, std::numeric_limits<int>::max(),
          {"Structure outline rendering distance on Carpet clients.", {"creative", "client"}, {"96", "192", "2048"}});
  text("creativeFlySpeed", flySpeed, [](auto &s) {
    double n;
    return parse(s, n) && std::isfinite(n) && n >= 0;
  }, {"Creative flying speed multiplier on Carpet clients.", {"creative", "client"}, {"1.0"}});
  rules.back().numeric = true;
  text("creativeFlyDrag", flyDrag, [](auto &s) {
    double n;
    return parse(s, n) && n >= 0 && n <= 1;
  }, {"Creative flying drag on Carpet clients.", {"creative", "client"}, {"0.09", "1.0"}});
  rules.back().numeric = true;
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
  const auto previous = rule.read();
  rule.write(value);
  if (previous != rule.read()) {
    if (!superSecretSetting)
      rule.revision = ++rulesRevision;
    if (rule.key.starts_with("command") || rule.key == "carpetCommandPermissionLevel" ||
        rule.key == "hopperCounters")
      ++commandsRevision;
  }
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
    feedback.add(", ").add("[" + menu::label("change_permanently") + "?]", "aqua")
        .link("setDefault " + rule.key + " " + rule.read(),
              menu::label("change_permanently_tooltip", "carpet.conf"), true, "white");
  else if (op == Operation::Save)
    feedback.add(" (saved to carpet.conf)", "gray");
  else if (op == Operation::Remove)
    feedback.add(" (removed from carpet.conf)", "gray");
  feedback.send(src);
  return 1;
}
} // namespace

std::string_view version() { return TUFF_CARPET_VERSION; }

nbt::Tag rulePacket(std::uint64_t since) {
  using nbt::Tag;
  auto values = Tag::makeCompound();
  for (const auto &rule : registry()) {
    if (rule.revision <= since)
      continue;
    auto entry = Tag::makeCompound();
    entry.put("Value", Tag::makeString(rule.read()));
    entry.put("Manager", Tag::makeString("carpet"));
    entry.put("Rule", Tag::makeString(rule.key));
    values.put(rule.key, std::move(entry));
  }
  auto packet = Tag::makeCompound();
  packet.put("Rules", std::move(values));
  return packet;
}

void loadSettings(const std::filesystem::path &dir, const Context &, bool readOnly) {
  path = dir.empty() || readOnly ? std::filesystem::path{} : dir / "carpet.conf";
  locked = false;
  defaults.clear();
  extra.clear();
  ++commandsRevision;
  ++rulesRevision;
  for (auto &r : registry()) {
    r.write(r.initial);
    r.revision = rulesRevision;
  }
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
      case Page::Home: title = menu::label("current_settings_header", "Carpet Mod") + ":"; break;
      case Page::All: title = menu::label("all_mod_settings", "Carpet Mod") + ":"; break;
      case Page::Saved: title = menu::label("current_from_file_header", "Carpet Mod", "carpet.conf") + ":"; break;
      case Page::Search:
        query = args.getString("tag");
        title = menu::label("mod_settings_matching", "Carpet Mod", menu::display(query)) + ":";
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
        menu::Line{}.add("Carpet Mod " + menu::label("version") + ": " TUFF_CARPET_VERSION " (TUFF)", "gray").send(src);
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
