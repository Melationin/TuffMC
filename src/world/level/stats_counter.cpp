#include "tuff/world/level/stats_counter.hpp"

#include "picojson.h"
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
  picojson::object statsObj;
  for (std::size_t i = 0; i < kStatCategoryCount; ++i) {
    if (stats_[i].empty())
      continue;
    picojson::object catObj;
    for (const auto &[key, val] : stats_[i])
      catObj.emplace(key, picojson::value(static_cast<double>(val)));
    statsObj.emplace(std::string(kStatCategoryIds[i]),
                     picojson::value(std::move(catObj)));
  }
  picojson::object rootObj;
  rootObj.emplace("stats", picojson::value(std::move(statsObj)));
  rootObj.emplace("DataVersion",
                  picojson::value(static_cast<double>(kDataVersion)));
  return picojson::value(std::move(rootObj)).serialize(true);
}

bool ServerStatsCounter::loadJson(std::string_view jsonText,
                                  std::string *outError) {
  picojson::value root;
  std::string err;
  picojson::parse(root, jsonText.begin(), jsonText.end(), &err);
  if (!err.empty() || !root.is<picojson::object>()) {
    if (outError)
      *outError = err.empty() ? "stats JSON must be an object" : err;
    return false;
  }
  clear();
  const auto &rootObj = root.get<picojson::object>();
  auto statsIt = rootObj.find("stats");
  if (statsIt == rootObj.end() || !statsIt->second.is<picojson::object>()) {
    return true;
  }
  for (const auto &[catKey, catVal] : statsIt->second.get<picojson::object>()) {
    const auto catOpt = statCategoryFromId(catKey);
    if (!catOpt || !catVal.is<picojson::object>())
      continue;
    const auto idx = static_cast<std::size_t>(*catOpt);
    for (const auto &[entryKey, entryVal] : catVal.get<picojson::object>()) {
      if (!entryVal.is<double>())
        continue;
      stats_[idx][normalizeId(entryKey)] =
          static_cast<std::int32_t>(entryVal.get<double>());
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
