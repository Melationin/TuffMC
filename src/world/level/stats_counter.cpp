#include "tuff/world/level/stats_counter.hpp"

#include "tuff/core/json.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/storage/world_layout.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace tuff {
namespace {

constexpr std::array<std::string_view, kStatCategoryCount> kStatCategoryIds = {
    "minecraft:mined",    "minecraft:crafted", "minecraft:used",
    "minecraft:broken",   "minecraft:picked_up", "minecraft:dropped",
    "minecraft:killed",   "minecraft:killed_by", "minecraft:custom",
};

// Exact registration order from net.minecraft.stats.Stats (26.1, 77 entries).
constexpr std::array<std::string_view, 77> kCustomStatNames = {
    "minecraft:leave_game",
    "minecraft:play_time",
    "minecraft:total_world_time",
    "minecraft:time_since_death",
    "minecraft:time_since_rest",
    "minecraft:sneak_time",
    "minecraft:walk_one_cm",
    "minecraft:crouch_one_cm",
    "minecraft:sprint_one_cm",
    "minecraft:walk_on_water_one_cm",
    "minecraft:fall_one_cm",
    "minecraft:climb_one_cm",
    "minecraft:fly_one_cm",
    "minecraft:walk_under_water_one_cm",
    "minecraft:minecart_one_cm",
    "minecraft:boat_one_cm",
    "minecraft:pig_one_cm",
    "minecraft:happy_ghast_one_cm",
    "minecraft:horse_one_cm",
    "minecraft:aviate_one_cm",
    "minecraft:swim_one_cm",
    "minecraft:strider_one_cm",
    "minecraft:nautilus_one_cm",
    "minecraft:jump",
    "minecraft:drop",
    "minecraft:damage_dealt",
    "minecraft:damage_dealt_absorbed",
    "minecraft:damage_dealt_resisted",
    "minecraft:damage_taken",
    "minecraft:damage_blocked_by_shield",
    "minecraft:damage_absorbed",
    "minecraft:damage_resisted",
    "minecraft:deaths",
    "minecraft:mob_kills",
    "minecraft:animals_bred",
    "minecraft:player_kills",
    "minecraft:fish_caught",
    "minecraft:talked_to_villager",
    "minecraft:traded_with_villager",
    "minecraft:eat_cake_slice",
    "minecraft:fill_cauldron",
    "minecraft:use_cauldron",
    "minecraft:clean_armor",
    "minecraft:clean_banner",
    "minecraft:clean_shulker_box",
    "minecraft:interact_with_brewingstand",
    "minecraft:interact_with_beacon",
    "minecraft:inspect_dropper",
    "minecraft:inspect_hopper",
    "minecraft:inspect_dispenser",
    "minecraft:play_noteblock",
    "minecraft:tune_noteblock",
    "minecraft:pot_flower",
    "minecraft:trigger_trapped_chest",
    "minecraft:open_enderchest",
    "minecraft:enchant_item",
    "minecraft:play_record",
    "minecraft:interact_with_furnace",
    "minecraft:interact_with_crafting_table",
    "minecraft:open_chest",
    "minecraft:sleep_in_bed",
    "minecraft:open_shulker_box",
    "minecraft:open_barrel",
    "minecraft:interact_with_blast_furnace",
    "minecraft:interact_with_smoker",
    "minecraft:interact_with_lectern",
    "minecraft:interact_with_campfire",
    "minecraft:interact_with_cartography_table",
    "minecraft:interact_with_loom",
    "minecraft:interact_with_stonecutter",
    "minecraft:bell_ring",
    "minecraft:raid_trigger",
    "minecraft:raid_win",
    "minecraft:interact_with_anvil",
    "minecraft:interact_with_grindstone",
    "minecraft:target_hit",
    "minecraft:interact_with_smithing_table",
};

std::string normalizeId(std::string_view raw) {
  if (raw.empty())
    return {};
  if (raw.find(':') != std::string_view::npos)
    return std::string(raw);
  std::string out;
  out.reserve(10 + raw.size());
  out.append("minecraft:");
  out.append(raw);
  return out;
}

std::uint64_t processRandomPrefix() {
  static const std::uint64_t prefix = [] {
    try {
      std::random_device device;
      return (static_cast<std::uint64_t>(device()) << 32) ^
             static_cast<std::uint64_t>(device());
    } catch (const std::exception &) {
      return static_cast<std::uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count());
    }
  }();
  return prefix;
}

std::string tempFileSuffix() {
  static std::atomic<std::uint64_t> serial{0};
  const std::uint64_t seq = serial.fetch_add(1, std::memory_order_relaxed);
  const std::uint64_t mixed =
      (seq * 0x9e3779b97f4a7c15ull) ^ processRandomPrefix();
  return std::to_string(seq) + "." + std::to_string(mixed);
}

void writeUtf8Atomic(const std::filesystem::path &path,
                     std::string_view content) {
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      throw std::runtime_error("cannot create directory " + parent.string() +
                               ": " + ec.message());
    }
  }
  const std::string base = path.filename().string();
  for (int attempt = 0; attempt < 100; ++attempt) {
    const auto tmpPath = parent / (base + ".tmp." + tempFileSuffix());
    std::FILE *out = std::fopen(tmpPath.string().c_str(), "wbx");
    if (!out) {
      if (errno == EEXIST)
        continue;
      throw std::runtime_error("cannot create temporary file for " +
                               path.string());
    }
    const std::size_t written =
        content.empty() ? 0 : std::fwrite(content.data(), 1, content.size(), out);
    const bool flushed = std::fflush(out) == 0;
    const bool closed = std::fclose(out) == 0;
    if (written != content.size() || !flushed || !closed) {
      std::error_code ignored;
      std::filesystem::remove(tmpPath, ignored);
      throw std::runtime_error("failed writing temporary file " +
                               tmpPath.string());
    }
    std::error_code renameEc;
    std::filesystem::rename(tmpPath, path, renameEc);
    if (renameEc) {
      std::error_code ignored;
      std::filesystem::remove(tmpPath, ignored);
      throw std::runtime_error("failed renaming " + tmpPath.string() + " to " +
                               path.string() + ": " + renameEc.message());
    }
    return;
  }
  throw std::runtime_error("exhausted temporary filenames for " +
                           path.string());
}

} // namespace

std::string_view statCategoryId(StatCategory category) noexcept {
  const auto idx = static_cast<std::size_t>(category);
  return idx < kStatCategoryIds.size() ? kStatCategoryIds[idx]
                                       : kStatCategoryIds.back();
}

std::optional<StatCategory> statCategoryFromId(std::string_view id) noexcept {
  const bool hasNs = id.find(':') != std::string_view::npos;
  for (std::size_t i = 0; i < kStatCategoryIds.size(); ++i) {
    const std::string_view full = kStatCategoryIds[i];
    if (hasNs) {
      if (id == full)
        return static_cast<StatCategory>(i);
    } else {
      if (id == full.substr(10))
        return static_cast<StatCategory>(i);
    }
  }
  return std::nullopt;
}

int statCategoryProtocolId(StatCategory category) noexcept {
  return static_cast<int>(category);
}

std::optional<StatCategory> statCategoryFromProtocolId(int id) noexcept {
  if (id < 0 || id >= static_cast<int>(kStatCategoryCount))
    return std::nullopt;
  return static_cast<StatCategory>(id);
}

std::optional<int> customStatProtocolId(std::string_view key) noexcept {
  if (key.empty())
    return std::nullopt;
  const bool hasNs = key.find(':') != std::string_view::npos;
  for (std::size_t i = 0; i < kCustomStatNames.size(); ++i) {
    const std::string_view full = kCustomStatNames[i];
    if (hasNs) {
      if (key == full)
        return static_cast<int>(i);
    } else {
      if (key == full.substr(10))
        return static_cast<int>(i);
    }
  }
  return std::nullopt;
}

std::optional<std::string_view> customStatKeyFromProtocolId(int id) noexcept {
  if (id < 0 || static_cast<std::size_t>(id) >= kCustomStatNames.size())
    return std::nullopt;
  return kCustomStatNames[static_cast<std::size_t>(id)];
}

std::span<const std::string_view> builtinCustomStatNames() noexcept {
  return kCustomStatNames;
}

void ServerStatsCounter::increment(StatCategory category, std::string_view key,
                                   std::int32_t delta) {
  const std::string norm = normalizeId(key);
  if (norm.empty())
    return;
  const std::int64_t current = getValue(category, norm);
  const std::int64_t sum = current + static_cast<std::int64_t>(delta);
  const std::int32_t clamped = static_cast<std::int32_t>(
      std::min<std::int64_t>(sum, std::numeric_limits<std::int32_t>::max()));
  setValue(category, norm, clamped);
}

void ServerStatsCounter::setValue(StatCategory category, std::string_view key,
                                  std::int32_t value) {
  const std::string norm = normalizeId(key);
  if (norm.empty())
    return;
  const auto idx = static_cast<std::size_t>(category);
  if (idx >= kStatCategoryCount)
    return;
  stats_[idx][norm] = value;
  dirty_.emplace(category, norm);
}

std::int32_t ServerStatsCounter::getValue(StatCategory category,
                                          std::string_view key) const {
  const auto idx = static_cast<std::size_t>(category);
  if (idx >= kStatCategoryCount)
    return 0;
  const std::string norm = normalizeId(key);
  const auto it = stats_[idx].find(norm);
  return it == stats_[idx].end() ? 0 : it->second;
}

void ServerStatsCounter::markAllDirty() {
  for (std::size_t i = 0; i < kStatCategoryCount; ++i) {
    const auto cat = static_cast<StatCategory>(i);
    for (const auto &[k, _] : stats_[i])
      dirty_.emplace(cat, k);
  }
}

std::vector<StatEntry> ServerStatsCounter::dirtySnapshot() {
  std::vector<StatEntry> out = dirtySnapshotView();
  dirty_.clear();
  return out;
}

std::vector<StatEntry> ServerStatsCounter::dirtySnapshotView() const {
  std::vector<StatEntry> out;
  out.reserve(dirty_.size());
  for (const auto &[cat, key] : dirty_) {
    out.push_back(StatEntry{cat, key, getValue(cat, key)});
  }
  return out;
}

std::vector<StatEntry> ServerStatsCounter::allStats() const {
  std::vector<StatEntry> out;
  for (std::size_t i = 0; i < kStatCategoryCount; ++i) {
    const auto cat = static_cast<StatCategory>(i);
    for (const auto &[k, v] : stats_[i])
      out.push_back(StatEntry{cat, k, v});
  }
  return out;
}

void ServerStatsCounter::clear() {
  for (auto &m : stats_)
    m.clear();
  dirty_.clear();
}

std::size_t ServerStatsCounter::size() const noexcept {
  std::size_t total = 0;
  for (const auto &m : stats_)
    total += m.size();
  return total;
}

std::filesystem::path
ServerStatsCounter::statsFilePath(const std::filesystem::path &worldDir,
                                  std::string_view dashedUuid) {
  return storage::WorldLayout(worldDir).playerStats(dashedUuid);
}

std::string ServerStatsCounter::saveJson() const {
  JsonMutDoc doc;
  JsonMutVal statsObj = doc.makeObject();
  for (std::size_t i = 0; i < kStatCategoryCount; ++i) {
    if (stats_[i].empty())
      continue;
    JsonMutVal catObj = doc.makeObject();
    for (const auto &[key, val] : stats_[i])
      catObj.putInt(key, val);
    statsObj.put(kStatCategoryIds[i], catObj);
  }
  JsonMutVal rootObj = doc.makeObject();
  rootObj.put("stats", statsObj);
  rootObj.putInt("DataVersion", kDataVersion);
  doc.setRoot(rootObj);
  return doc.serialize(true);
}

namespace {

bool isValidStatKey(StatCategory category,
                    std::string_view normalizedKey) noexcept {
  if (normalizedKey.empty())
    return false;
  switch (category) {
  case StatCategory::Mined:
    return findBlockIndex(normalizedKey).has_value();
  case StatCategory::Crafted:
  case StatCategory::Used:
  case StatCategory::Broken:
  case StatCategory::PickedUp:
  case StatCategory::Dropped:
    return findItemIndex(normalizedKey).has_value();
  case StatCategory::Killed:
  case StatCategory::KilledBy:
    return findEntityTypeIndex(normalizedKey).has_value();
  case StatCategory::Custom:
    return customStatProtocolId(normalizedKey).has_value();
  }
  return false;
}

// Versioned DataFixer renames for minecraft:custom stats matching Java 26.1
// DataFixers.java:707-711 (v1510 SwimStatsRenameFix) and :1040 (v2710).
std::string upgradeCustomStatKey(std::string key, std::int32_t dataVersion,
                                 bool allowSwimRename) {
  if (dataVersion < 1510) {
    if (key == "minecraft:dive_one_cm") {
      key = "minecraft:walk_under_water_one_cm";
    } else if (allowSwimRename && key == "minecraft:swim_one_cm") {
      key = "minecraft:walk_on_water_one_cm";
    }
  }
  if (dataVersion < 2710) {
    if (key == "minecraft:play_one_minute")
      key = "minecraft:play_time";
  }
  return key;
}

// Pre-1.13 flat key unpacking matching Java 26.1 StatsCounterFix.java (v1451_6).
std::optional<std::pair<StatCategory, std::string>>
unpackPre113StatKey(std::string_view raw) {
  static constexpr std::pair<std::string_view, std::string_view> kLegacyCustom[] = {
          {"stat.leaveGame", "minecraft:leave_game"},
          {"stat.playOneMinute", "minecraft:play_one_minute"},
          {"stat.timeSinceDeath", "minecraft:time_since_death"},
          {"stat.sneakTime", "minecraft:sneak_time"},
          {"stat.walkOneCm", "minecraft:walk_one_cm"},
          {"stat.crouchOneCm", "minecraft:crouch_one_cm"},
          {"stat.sprintOneCm", "minecraft:sprint_one_cm"},
          {"stat.swimOneCm", "minecraft:swim_one_cm"},
          {"stat.fallOneCm", "minecraft:fall_one_cm"},
          {"stat.climbOneCm", "minecraft:climb_one_cm"},
          {"stat.flyOneCm", "minecraft:fly_one_cm"},
          {"stat.diveOneCm", "minecraft:dive_one_cm"},
          {"stat.minecartOneCm", "minecraft:minecart_one_cm"},
          {"stat.boatOneCm", "minecraft:boat_one_cm"},
          {"stat.pigOneCm", "minecraft:pig_one_cm"},
          {"stat.horseOneCm", "minecraft:horse_one_cm"},
          {"stat.aviateOneCm", "minecraft:aviate_one_cm"},
          {"stat.jump", "minecraft:jump"},
          {"stat.drop", "minecraft:drop"},
          {"stat.damageDealt", "minecraft:damage_dealt"},
          {"stat.damageTaken", "minecraft:damage_taken"},
          {"stat.deaths", "minecraft:deaths"},
          {"stat.mobKills", "minecraft:mob_kills"},
          {"stat.animalsBred", "minecraft:animals_bred"},
          {"stat.playerKills", "minecraft:player_kills"},
          {"stat.fishCaught", "minecraft:fish_caught"},
          {"stat.talkedToVillager", "minecraft:talked_to_villager"},
          {"stat.tradedWithVillager", "minecraft:traded_with_villager"},
          {"stat.cakeSlicesEaten", "minecraft:eat_cake_slice"},
          {"stat.cauldronFilled", "minecraft:fill_cauldron"},
          {"stat.cauldronUsed", "minecraft:use_cauldron"},
          {"stat.armorCleaned", "minecraft:clean_armor"},
          {"stat.bannerCleaned", "minecraft:clean_banner"},
          {"stat.brewingstandInteraction", "minecraft:interact_with_brewingstand"},
          {"stat.beaconInteraction", "minecraft:interact_with_beacon"},
          {"stat.dropperInspected", "minecraft:inspect_dropper"},
          {"stat.hopperInspected", "minecraft:inspect_hopper"},
          {"stat.dispenserInspected", "minecraft:inspect_dispenser"},
          {"stat.noteblockPlayed", "minecraft:play_noteblock"},
          {"stat.noteblockTuned", "minecraft:tune_noteblock"},
          {"stat.flowerPotted", "minecraft:pot_flower"},
          {"stat.trappedChestTriggered", "minecraft:trigger_trapped_chest"},
          {"stat.enderchestOpened", "minecraft:open_enderchest"},
          {"stat.itemEnchanted", "minecraft:enchant_item"},
          {"stat.recordPlayed", "minecraft:play_record"},
          {"stat.furnaceInteraction", "minecraft:interact_with_furnace"},
          {"stat.craftingTableInteraction",
           "minecraft:interact_with_crafting_table"},
          {"stat.chestOpened", "minecraft:open_chest"},
          {"stat.sleepInBed", "minecraft:sleep_in_bed"},
          {"stat.shulkerBoxOpened", "minecraft:open_shulker_box"},
  };
  for (const auto &[legacy, modern] : kLegacyCustom) {
    if (raw == legacy)
      return std::make_pair(StatCategory::Custom, std::string(modern));
  }
  const std::size_t dot1 = raw.find('.');
  if (dot1 == std::string_view::npos)
    return std::nullopt;
  const std::size_t dot2 = raw.find('.', dot1 + 1);
  if (dot2 == std::string_view::npos || dot2 + 1 >= raw.size())
    return std::nullopt;
  const std::string_view prefix = raw.substr(0, dot2);
  std::string rest(raw.substr(dot2 + 1));
  std::replace(rest.begin(), rest.end(), '.', ':');
  if (prefix == "stat.mineBlock")
    return std::make_pair(StatCategory::Mined, normalizeId(rest));
  if (prefix == "stat.craftItem")
    return std::make_pair(StatCategory::Crafted, normalizeId(rest));
  if (prefix == "stat.useItem")
    return std::make_pair(StatCategory::Used, normalizeId(rest));
  if (prefix == "stat.breakItem")
    return std::make_pair(StatCategory::Broken, normalizeId(rest));
  if (prefix == "stat.pickup")
    return std::make_pair(StatCategory::PickedUp, normalizeId(rest));
  if (prefix == "stat.drop")
    return std::make_pair(StatCategory::Dropped, normalizeId(rest));
  if (prefix == "stat.killEntity")
    return std::make_pair(StatCategory::Killed, normalizeId(rest));
  if (prefix == "stat.entityKilledBy")
    return std::make_pair(StatCategory::KilledBy, normalizeId(rest));
  return std::nullopt;
}

} // namespace

bool ServerStatsCounter::loadJson(std::string_view jsonText,
                                  std::string *outError) {
  std::string err;
  JsonDoc doc = JsonDoc::parse(jsonText, &err);
  if (!doc || !doc.root().isObject()) {
    if (outError)
      *outError = err.empty() ? "stats JSON must be an object" : err;
    return false;
  }
  clear();
  // Matches ServerStatsCounter.java:138 — missing DataVersion defaults to 1343.
  const JsonVal dvVal = doc.root()["DataVersion"];
  const bool hasExplicitDv = dvVal.isNumber();
  const std::int32_t dataVersion =
      hasExplicitDv ? static_cast<std::int32_t>(dvVal.asInt64()) : 1343;

  JsonVal statsVal = doc.root()["stats"];
  if (!statsVal.isObject()) {
    // Support pre-1.13 flat stat files (StatsCounterFix v1451_6).
    if (dataVersion < 1451) {
      for (auto [rawKey, rawVal] : doc.root().entries()) {
        if (!rawVal.isNumber())
          continue;
        auto unpacked = unpackPre113StatKey(rawKey);
        if (!unpacked)
          continue;
        auto &[cat, normKey] = *unpacked;
        if (cat == StatCategory::Custom)
          normKey = upgradeCustomStatKey(std::move(normKey), dataVersion, true);
        if (!isValidStatKey(cat, normKey))
          continue;
        stats_[static_cast<std::size_t>(cat)][std::move(normKey)] =
            static_cast<std::int32_t>(rawVal.asInt64());
      }
    }
    return true;
  }
  for (auto [catKey, catVal] : statsVal.entries()) {
    const auto catOpt = statCategoryFromId(catKey);
    if (!catOpt || !catVal.isObject())
      continue;
    const auto idx = static_cast<std::size_t>(*catOpt);
    for (auto [entryKey, entryVal] : catVal.entries()) {
      if (!entryVal.isNumber())
        continue;
      std::string normKey = normalizeId(entryKey);
      if (*catOpt == StatCategory::Custom && dataVersion < kDataVersion) {
        normKey = upgradeCustomStatKey(std::move(normKey), dataVersion,
                                       hasExplicitDv);
      }
      if (!isValidStatKey(*catOpt, normKey))
        continue;
      stats_[idx][std::move(normKey)] =
          static_cast<std::int32_t>(entryVal.asInt64());
    }
  }
  return true;
}

void ServerStatsCounter::saveToFile(const std::filesystem::path &path) const {
  writeUtf8Atomic(path, saveJson());
}

bool ServerStatsCounter::loadFromFile(const std::filesystem::path &path,
                                      std::string *outError) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    clear();
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (outError)
      *outError = "cannot open " + path.string();
    return false;
  }
  std::ostringstream oss;
  oss << in.rdbuf();
  return loadJson(oss.str(), outError);
}

} // namespace tuff
