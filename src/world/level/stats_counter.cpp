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

template <std::size_t N>
void applyRenameTable(
    std::string &key,
    const std::array<std::pair<std::string_view, std::string_view>, N> &table) {
  for (const auto &[from, to] : table) {
    if (key == from) {
      key = std::string(to);
      return;
    }
  }
}

// Shared block & item rename tables matching Java 26.1 DataFixers.java.
constexpr std::array<std::pair<std::string_view, std::string_view>, 20>
    kCoralRenamesV1480{{
        {"minecraft:blue_coral", "minecraft:tube_coral_block"},
        {"minecraft:pink_coral", "minecraft:brain_coral_block"},
        {"minecraft:purple_coral", "minecraft:bubble_coral_block"},
        {"minecraft:red_coral", "minecraft:fire_coral_block"},
        {"minecraft:yellow_coral", "minecraft:horn_coral_block"},
        {"minecraft:blue_coral_plant", "minecraft:tube_coral"},
        {"minecraft:pink_coral_plant", "minecraft:brain_coral"},
        {"minecraft:purple_coral_plant", "minecraft:bubble_coral"},
        {"minecraft:red_coral_plant", "minecraft:fire_coral"},
        {"minecraft:yellow_coral_plant", "minecraft:horn_coral"},
        {"minecraft:blue_coral_fan", "minecraft:tube_coral_fan"},
        {"minecraft:pink_coral_fan", "minecraft:brain_coral_fan"},
        {"minecraft:purple_coral_fan", "minecraft:bubble_coral_fan"},
        {"minecraft:red_coral_fan", "minecraft:fire_coral_fan"},
        {"minecraft:yellow_coral_fan", "minecraft:horn_coral_fan"},
        {"minecraft:blue_dead_coral", "minecraft:dead_tube_coral"},
        {"minecraft:pink_dead_coral", "minecraft:dead_brain_coral"},
        {"minecraft:purple_dead_coral", "minecraft:dead_bubble_coral"},
        {"minecraft:red_dead_coral", "minecraft:dead_fire_coral"},
        {"minecraft:yellow_dead_coral", "minecraft:dead_horn_coral"},
    }};

constexpr std::array<std::pair<std::string_view, std::string_view>, 14>
    kBlockRenameningV1510{{
        {"minecraft:portal", "minecraft:nether_portal"},
        {"minecraft:oak_bark", "minecraft:oak_wood"},
        {"minecraft:spruce_bark", "minecraft:spruce_wood"},
        {"minecraft:birch_bark", "minecraft:birch_wood"},
        {"minecraft:jungle_bark", "minecraft:jungle_wood"},
        {"minecraft:acacia_bark", "minecraft:acacia_wood"},
        {"minecraft:dark_oak_bark", "minecraft:dark_oak_wood"},
        {"minecraft:stripped_oak_bark", "minecraft:stripped_oak_wood"},
        {"minecraft:stripped_spruce_bark", "minecraft:stripped_spruce_wood"},
        {"minecraft:stripped_birch_bark", "minecraft:stripped_birch_wood"},
        {"minecraft:stripped_jungle_bark", "minecraft:stripped_jungle_wood"},
        {"minecraft:stripped_acacia_bark", "minecraft:stripped_acacia_wood"},
        {"minecraft:stripped_dark_oak_bark", "minecraft:stripped_dark_oak_wood"},
        {"minecraft:mob_spawner", "minecraft:spawner"},
    }};

constexpr std::array<std::pair<std::string_view, std::string_view>, 20>
    kCopperRenamesV2690{{
        {"minecraft:weathered_copper_block", "minecraft:oxidized_copper_block"},
        {"minecraft:semi_weathered_copper_block", "minecraft:weathered_copper_block"},
        {"minecraft:lightly_weathered_copper_block", "minecraft:exposed_copper_block"},
        {"minecraft:weathered_cut_copper", "minecraft:oxidized_cut_copper"},
        {"minecraft:semi_weathered_cut_copper", "minecraft:weathered_cut_copper"},
        {"minecraft:lightly_weathered_cut_copper", "minecraft:exposed_cut_copper"},
        {"minecraft:weathered_cut_copper_stairs", "minecraft:oxidized_cut_copper_stairs"},
        {"minecraft:semi_weathered_cut_copper_stairs", "minecraft:weathered_cut_copper_stairs"},
        {"minecraft:lightly_weathered_cut_copper_stairs", "minecraft:exposed_cut_copper_stairs"},
        {"minecraft:weathered_cut_copper_slab", "minecraft:oxidized_cut_copper_slab"},
        {"minecraft:semi_weathered_cut_copper_slab", "minecraft:weathered_cut_copper_slab"},
        {"minecraft:lightly_weathered_cut_copper_slab", "minecraft:exposed_cut_copper_slab"},
        {"minecraft:waxed_semi_weathered_copper", "minecraft:waxed_weathered_copper"},
        {"minecraft:waxed_lightly_weathered_copper", "minecraft:waxed_exposed_copper"},
        {"minecraft:waxed_semi_weathered_cut_copper", "minecraft:waxed_weathered_cut_copper"},
        {"minecraft:waxed_lightly_weathered_cut_copper", "minecraft:waxed_exposed_cut_copper"},
        {"minecraft:waxed_semi_weathered_cut_copper_stairs", "minecraft:waxed_weathered_cut_copper_stairs"},
        {"minecraft:waxed_lightly_weathered_cut_copper_stairs", "minecraft:waxed_exposed_cut_copper_stairs"},
        {"minecraft:waxed_semi_weathered_cut_copper_slab", "minecraft:waxed_weathered_cut_copper_slab"},
        {"minecraft:waxed_lightly_weathered_cut_copper_slab", "minecraft:waxed_exposed_cut_copper_slab"},
    }};

constexpr std::array<std::pair<std::string_view, std::string_view>, 4>
    kCopperSuffixRenamesV2691{{
        {"minecraft:waxed_copper", "minecraft:waxed_copper_block"},
        {"minecraft:oxidized_copper_block", "minecraft:oxidized_copper"},
        {"minecraft:weathered_copper_block", "minecraft:weathered_copper"},
        {"minecraft:exposed_copper_block", "minecraft:exposed_copper"},
    }};

constexpr std::array<std::pair<std::string_view, std::string_view>, 17>
    kGrimstoneRenamesV2696{{
        {"minecraft:grimstone", "minecraft:deepslate"},
        {"minecraft:grimstone_slab", "minecraft:cobbled_deepslate_slab"},
        {"minecraft:grimstone_stairs", "minecraft:cobbled_deepslate_stairs"},
        {"minecraft:grimstone_wall", "minecraft:cobbled_deepslate_wall"},
        {"minecraft:polished_grimstone", "minecraft:polished_deepslate"},
        {"minecraft:polished_grimstone_slab", "minecraft:polished_deepslate_slab"},
        {"minecraft:polished_grimstone_stairs", "minecraft:polished_deepslate_stairs"},
        {"minecraft:polished_grimstone_wall", "minecraft:polished_deepslate_wall"},
        {"minecraft:grimstone_tiles", "minecraft:deepslate_tiles"},
        {"minecraft:grimstone_tile_slab", "minecraft:deepslate_tile_slab"},
        {"minecraft:grimstone_tile_stairs", "minecraft:deepslate_tile_stairs"},
        {"minecraft:grimstone_tile_wall", "minecraft:deepslate_tile_wall"},
        {"minecraft:grimstone_bricks", "minecraft:deepslate_bricks"},
        {"minecraft:grimstone_brick_slab", "minecraft:deepslate_brick_slab"},
        {"minecraft:grimstone_brick_stairs", "minecraft:deepslate_brick_stairs"},
        {"minecraft:grimstone_brick_wall", "minecraft:deepslate_brick_wall"},
        {"minecraft:chiseled_grimstone", "minecraft:chiseled_deepslate"},
    }};

// Versioned BlockRenameFix chain for minecraft:mined stats matching Java 26.1
// DataFixers.java + V1451_6.java:102.
std::string upgradeBlockStatKey(std::string key, std::int32_t dataVersion) {
  if (dataVersion < 1474 && key == "minecraft:purple_shulker_box")
    key = "minecraft:shulker_box";
  if (dataVersion < 1475) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1475{{
        {"minecraft:flowing_water", "minecraft:water"},
        {"minecraft:flowing_lava", "minecraft:lava"},
    }};
    applyRenameTable(key, kV1475);
  }
  if (dataVersion < 1480)
    applyRenameTable(key, kCoralRenamesV1480);
  if (dataVersion < 1484) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1484{{
        {"minecraft:sea_grass", "minecraft:seagrass"},
        {"minecraft:tall_sea_grass", "minecraft:tall_seagrass"},
    }};
    applyRenameTable(key, kV1484);
  }
  if (dataVersion < 1487) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1487{{
        {"minecraft:prismarine_bricks_slab", "minecraft:prismarine_brick_slab"},
        {"minecraft:prismarine_bricks_stairs", "minecraft:prismarine_brick_stairs"},
    }};
    applyRenameTable(key, kV1487);
  }
  if (dataVersion < 1488) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1488{{
        {"minecraft:kelp_top", "minecraft:kelp"},
        {"minecraft:kelp", "minecraft:kelp_plant"},
    }};
    applyRenameTable(key, kV1488);
  }
  if (dataVersion < 1490 && key == "minecraft:melon_block")
    key = "minecraft:melon";
  if (dataVersion < 1510)
    applyRenameTable(key, kBlockRenameningV1510);
  if (dataVersion < 1515) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kV1515{{
        {"minecraft:tube_coral_fan", "minecraft:tube_coral_wall_fan"},
        {"minecraft:brain_coral_fan", "minecraft:brain_coral_wall_fan"},
        {"minecraft:bubble_coral_fan", "minecraft:bubble_coral_wall_fan"},
        {"minecraft:fire_coral_fan", "minecraft:fire_coral_wall_fan"},
        {"minecraft:horn_coral_fan", "minecraft:horn_coral_wall_fan"},
    }};
    applyRenameTable(key, kV1515);
  }
  if (dataVersion < 1802) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kV1802{{
        {"minecraft:stone_slab", "minecraft:smooth_stone_slab"},
        {"minecraft:sign", "minecraft:oak_sign"},
        {"minecraft:wall_sign", "minecraft:oak_wall_sign"},
    }};
    applyRenameTable(key, kV1802);
  }
  if (dataVersion < 2209 && key == "minecraft:bee_hive")
    key = "minecraft:beehive";
  if (dataVersion < 2508) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV2508{{
        {"minecraft:warped_fungi", "minecraft:warped_fungus"},
        {"minecraft:crimson_fungi", "minecraft:crimson_fungus"},
    }};
    applyRenameTable(key, kV2508);
  }
  if (dataVersion < 2528) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kV2528{{
        {"minecraft:soul_fire_torch", "minecraft:soul_torch"},
        {"minecraft:soul_fire_wall_torch", "minecraft:soul_wall_torch"},
        {"minecraft:soul_fire_lantern", "minecraft:soul_lantern"},
    }};
    applyRenameTable(key, kV2528);
  }
  if (dataVersion < 2680 && key == "minecraft:grass_path")
    key = "minecraft:dirt_path";
  if (dataVersion < 2690)
    applyRenameTable(key, kCopperRenamesV2690);
  if (dataVersion < 2691)
    applyRenameTable(key, kCopperSuffixRenamesV2691);
  if (dataVersion < 2696)
    applyRenameTable(key, kGrimstoneRenamesV2696);
  if (dataVersion < 2700) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV2700{{
        {"minecraft:cave_vines_head", "minecraft:cave_vines"},
        {"minecraft:cave_vines_body", "minecraft:cave_vines_plant"},
    }};
    applyRenameTable(key, kV2700);
  }
  if (dataVersion < 2717 && key == "minecraft:azalea_leaves_flowers")
    key = "minecraft:flowering_azalea_leaves";
  if (dataVersion < 3692 && key == "minecraft:grass")
    key = "minecraft:short_grass";
  if (dataVersion < 4541 && key == "minecraft:chain")
    key = "minecraft:iron_chain";
  return key;
}

// Versioned ItemRenameFix chain for crafted/used/broken/picked_up/dropped
// stats matching Java 26.1 DataFixers.java + V1451_6.java:95,103-107.
std::string upgradeItemStatKey(std::string key, std::int32_t dataVersion) {
  if (dataVersion < 502 && key == "minecraft:cooked_fished")
    key = "minecraft:cooked_fish";
  if (dataVersion < 820 && key == "minecraft:totem")
    key = "minecraft:totem_of_undying";
  if (dataVersion < 1474 && key == "minecraft:purple_shulker_box")
    key = "minecraft:shulker_box";
  if (dataVersion < 1480)
    applyRenameTable(key, kCoralRenamesV1480);
  if (dataVersion < 1483 && key == "minecraft:puffer_fish_spawn_egg")
    key = "minecraft:pufferfish_spawn_egg";
  if (dataVersion < 1484) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1484{{
        {"minecraft:sea_grass", "minecraft:seagrass"},
        {"minecraft:tall_sea_grass", "minecraft:tall_seagrass"},
    }};
    applyRenameTable(key, kV1484);
  }
  if (dataVersion < 1486) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1486{{
        {"minecraft:salmon_mob_spawn_egg", "minecraft:salmon_spawn_egg"},
        {"minecraft:cod_mob_spawn_egg", "minecraft:cod_spawn_egg"},
    }};
    applyRenameTable(key, kV1486);
  }
  if (dataVersion < 1487) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1487{{
        {"minecraft:prismarine_bricks_slab", "minecraft:prismarine_brick_slab"},
        {"minecraft:prismarine_bricks_stairs", "minecraft:prismarine_brick_stairs"},
    }};
    applyRenameTable(key, kV1487);
  }
  if (dataVersion < 1488 && key == "minecraft:kelp_top")
    key = "minecraft:kelp";
  if (dataVersion < 1490) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kV1490{{
        {"minecraft:melon_block", "minecraft:melon"},
        {"minecraft:melon", "minecraft:melon_slice"},
        {"minecraft:speckled_melon", "minecraft:glistering_melon_slice"},
    }};
    applyRenameTable(key, kV1490);
  }
  if (dataVersion < 1510) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kItemExtraV1510{{
        {"minecraft:clownfish", "minecraft:tropical_fish"},
        {"minecraft:chorus_fruit_popped", "minecraft:popped_chorus_fruit"},
        {"minecraft:evocation_illager_spawn_egg", "minecraft:evoker_spawn_egg"},
        {"minecraft:vindication_illager_spawn_egg", "minecraft:vindicator_spawn_egg"},
    }};
    const std::string before = key;
    applyRenameTable(key, kBlockRenameningV1510);
    if (key == before)
      applyRenameTable(key, kItemExtraV1510);
  }
  if (dataVersion < 1800) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kV1800{{
        {"minecraft:cactus_green", "minecraft:green_dye"},
        {"minecraft:rose_red", "minecraft:red_dye"},
        {"minecraft:dandelion_yellow", "minecraft:yellow_dye"},
    }};
    applyRenameTable(key, kV1800);
  }
  if (dataVersion < 1802) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1802{{
        {"minecraft:stone_slab", "minecraft:smooth_stone_slab"},
        {"minecraft:sign", "minecraft:oak_sign"},
    }};
    applyRenameTable(key, kV1802);
  }
  if (dataVersion < 1928 && key == "minecraft:illager_beast_spawn_egg")
    key = "minecraft:ravager_spawn_egg";
  if (dataVersion < 2209 && key == "minecraft:bee_hive")
    key = "minecraft:beehive";
  if (dataVersion < 2508) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV2508{{
        {"minecraft:warped_fungi", "minecraft:warped_fungus"},
        {"minecraft:crimson_fungi", "minecraft:crimson_fungus"},
    }};
    applyRenameTable(key, kV2508);
  }
  if (dataVersion < 2509 && key == "minecraft:zombie_pigman_spawn_egg")
    key = "minecraft:zombified_piglin_spawn_egg";
  if (dataVersion < 2528) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV2528{{
        {"minecraft:soul_fire_torch", "minecraft:soul_torch"},
        {"minecraft:soul_fire_lantern", "minecraft:soul_lantern"},
    }};
    applyRenameTable(key, kV2528);
  }
  if (dataVersion < 2680 && key == "minecraft:grass_path")
    key = "minecraft:dirt_path";
  if (dataVersion < 2690)
    applyRenameTable(key, kCopperRenamesV2690);
  if (dataVersion < 2691)
    applyRenameTable(key, kCopperSuffixRenamesV2691);
  if (dataVersion < 2696)
    applyRenameTable(key, kGrimstoneRenamesV2696);
  if (dataVersion < 2717 && key == "minecraft:azalea_leaves_flowers")
    key = "minecraft:flowering_azalea_leaves";
  if (dataVersion < 3438) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kV3438{{
        {"minecraft:pottery_shard_archer", "minecraft:archer_pottery_shard"},
        {"minecraft:pottery_shard_prize", "minecraft:prize_pottery_shard"},
        {"minecraft:pottery_shard_arms_up", "minecraft:arms_up_pottery_shard"},
        {"minecraft:pottery_shard_skull", "minecraft:skull_pottery_shard"},
    }};
    applyRenameTable(key, kV3438);
  }
  if (dataVersion < 3447) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 20> kV3447{{
        {"minecraft:angler_pottery_shard", "minecraft:angler_pottery_sherd"},
        {"minecraft:archer_pottery_shard", "minecraft:archer_pottery_sherd"},
        {"minecraft:arms_up_pottery_shard", "minecraft:arms_up_pottery_sherd"},
        {"minecraft:blade_pottery_shard", "minecraft:blade_pottery_sherd"},
        {"minecraft:brewer_pottery_shard", "minecraft:brewer_pottery_sherd"},
        {"minecraft:burn_pottery_shard", "minecraft:burn_pottery_sherd"},
        {"minecraft:danger_pottery_shard", "minecraft:danger_pottery_sherd"},
        {"minecraft:explorer_pottery_shard", "minecraft:explorer_pottery_sherd"},
        {"minecraft:friend_pottery_shard", "minecraft:friend_pottery_sherd"},
        {"minecraft:heart_pottery_shard", "minecraft:heart_pottery_sherd"},
        {"minecraft:heartbreak_pottery_shard", "minecraft:heartbreak_pottery_sherd"},
        {"minecraft:howl_pottery_shard", "minecraft:howl_pottery_sherd"},
        {"minecraft:miner_pottery_shard", "minecraft:miner_pottery_sherd"},
        {"minecraft:mourner_pottery_shard", "minecraft:mourner_pottery_sherd"},
        {"minecraft:plenty_pottery_shard", "minecraft:plenty_pottery_sherd"},
        {"minecraft:prize_pottery_shard", "minecraft:prize_pottery_sherd"},
        {"minecraft:sheaf_pottery_shard", "minecraft:sheaf_pottery_sherd"},
        {"minecraft:shelter_pottery_shard", "minecraft:shelter_pottery_sherd"},
        {"minecraft:skull_pottery_shard", "minecraft:skull_pottery_sherd"},
        {"minecraft:snort_pottery_shard", "minecraft:snort_pottery_sherd"},
    }};
    applyRenameTable(key, kV3447);
  }
  if (dataVersion < 3692 && key == "minecraft:grass")
    key = "minecraft:short_grass";
  if (dataVersion < 3800 && key == "minecraft:scute")
    key = "minecraft:turtle_scute";
  if (dataVersion < 4541 && key == "minecraft:chain")
    key = "minecraft:iron_chain";
  return key;
}

// Versioned entity rename chain for killed / killed_by stats matching Java 26.1
// DataFixers.java + V1451_6.java:108-109.
std::string upgradeEntityStatKey(std::string key, std::int32_t dataVersion) {
  if (dataVersion < 1483 && key == "minecraft:puffer_fish")
    key = "minecraft:pufferfish";
  if (dataVersion < 1486) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 2> kV1486{{
        {"minecraft:salmon_mob", "minecraft:salmon"},
        {"minecraft:cod_mob", "minecraft:cod"},
    }};
    applyRenameTable(key, kV1486);
  }
  if (dataVersion < 1510) {
    if (key.starts_with("minecraft:bred_"))
      key = "minecraft:" + key.substr(std::string_view("minecraft:bred_").size());
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kV1510{{
        {"minecraft:commandblock_minecart", "minecraft:command_block_minecart"},
        {"minecraft:ender_crystal", "minecraft:end_crystal"},
        {"minecraft:snowman", "minecraft:snow_golem"},
        {"minecraft:evocation_illager", "minecraft:evoker"},
        {"minecraft:evocation_fangs", "minecraft:evoker_fangs"},
        {"minecraft:illusion_illager", "minecraft:illusioner"},
        {"minecraft:vindication_illager", "minecraft:vindicator"},
        {"minecraft:villager_golem", "minecraft:iron_golem"},
        {"minecraft:xp_orb", "minecraft:experience_orb"},
        {"minecraft:xp_bottle", "minecraft:experience_bottle"},
        {"minecraft:eye_of_ender_signal", "minecraft:eye_of_ender"},
        {"minecraft:fireworks_rocket", "minecraft:firework_rocket"},
    }};
    applyRenameTable(key, kV1510);
  }
  if (dataVersion < 1928 && key == "minecraft:illager_beast")
    key = "minecraft:ravager";
  if (dataVersion < 2509 && key == "minecraft:zombie_pigman")
    key = "minecraft:zombified_piglin";
  return key;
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

std::string upgradeStatKey(StatCategory category, std::string key,
                           std::int32_t dataVersion, bool allowSwimRename) {
  if (dataVersion >= ServerStatsCounter::kDataVersion)
    return key;
  switch (category) {
  case StatCategory::Mined:
    return upgradeBlockStatKey(std::move(key), dataVersion);
  case StatCategory::Crafted:
  case StatCategory::Used:
  case StatCategory::Broken:
  case StatCategory::PickedUp:
  case StatCategory::Dropped:
    return upgradeItemStatKey(std::move(key), dataVersion);
  case StatCategory::Killed:
  case StatCategory::KilledBy:
    return upgradeEntityStatKey(std::move(key), dataVersion);
  case StatCategory::Custom:
    return upgradeCustomStatKey(std::move(key), dataVersion, allowSwimRename);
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
        normKey = upgradeStatKey(cat, std::move(normKey), dataVersion, true);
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
      if (dataVersion < kDataVersion) {
        normKey = upgradeStatKey(*catOpt, std::move(normKey), dataVersion,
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
