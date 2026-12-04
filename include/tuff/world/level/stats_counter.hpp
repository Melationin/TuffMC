#pragma once
/// @file stats_counter.hpp
/// @brief 原版 26.1 玩家统计系统（`StatCategory`、`ServerStatsCounter`）与 JSON 持久化。
///
/// 源码对照：`net/minecraft/stats/{Stats,StatType,Stat,StatsCounter,ServerStatsCounter}`。
/// 本头文件位于 `tuff_core`，严禁引入任何 `tuff/network/*` 头文件。

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tuff {

/// 26.1 `BuiltInRegistries.STAT_TYPE` 全 9 类统计注册表（枚举值即协议注册表 ID 0..8）。
enum class StatCategory : std::uint8_t {
  Mined = 0,     // minecraft:mined     (BuiltInRegistries.BLOCK)
  Crafted = 1,   // minecraft:crafted   (BuiltInRegistries.ITEM)
  Used = 2,      // minecraft:used      (BuiltInRegistries.ITEM)
  Broken = 3,    // minecraft:broken    (BuiltInRegistries.ITEM)
  PickedUp = 4,  // minecraft:picked_up (BuiltInRegistries.ITEM)
  Dropped = 5,   // minecraft:dropped   (BuiltInRegistries.ITEM)
  Killed = 6,    // minecraft:killed    (BuiltInRegistries.ENTITY_TYPE)
  KilledBy = 7,  // minecraft:killed_by (BuiltInRegistries.ENTITY_TYPE)
  Custom = 8,    // minecraft:custom    (BuiltInRegistries.CUSTOM_STAT)
};

inline constexpr std::size_t kStatCategoryCount = 9;

std::string_view statCategoryId(StatCategory category) noexcept;
std::optional<StatCategory> statCategoryFromId(std::string_view id) noexcept;
int statCategoryProtocolId(StatCategory category) noexcept;
std::optional<StatCategory> statCategoryFromProtocolId(int id) noexcept;

/// 26.1 `BuiltInRegistries.CUSTOM_STAT` 协议注册表 ID（0..76）与名称互查。
std::optional<int> customStatProtocolId(std::string_view key) noexcept;
std::optional<std::string_view> customStatKeyFromProtocolId(int id) noexcept;
std::span<const std::string_view> builtinCustomStatNames() noexcept;

/// 单条统计快照条目。
struct StatEntry {
  StatCategory category = StatCategory::Custom;
  std::string key;
  std::int32_t value = 0;

  bool operator==(const StatEntry &) const = default;
};

/// 玩家统计计数器（对齐 26.1 `ServerStatsCounter`）。
class ServerStatsCounter {
public:
  static constexpr std::int32_t kDataVersion = 4786;

  ServerStatsCounter() = default;

  /// 按饱和加法累加统计值（对齐 `StatsCounter::increment` 的 `INT32_MAX` 上限）。
  void increment(StatCategory category, std::string_view key,
                 std::int32_t delta = 1);

  void setValue(StatCategory category, std::string_view key,
                std::int32_t value);

  std::int32_t getValue(StatCategory category, std::string_view key) const;

  void markAllDirty();
  void clearDirty() noexcept { dirty_.clear(); }
  bool hasDirty() const noexcept { return !dirty_.empty(); }

  /// 返回自上次消费以来发生变更的统计条目，并清空脏集合。
  std::vector<StatEntry> dirtySnapshot();

  /// 只读预览当前脏集合（不清空脏标记）。
  std::vector<StatEntry> dirtySnapshotView() const;

  /// 返回全部非零/已记录统计条目（按类别与键有序排列）。
  std::vector<StatEntry> allStats() const;

  void clear();
  std::size_t size() const noexcept;

  /// 原版 `<worldDir>/stats/<uuid>.json` 路径工具与 JSON 持久化。
  static std::filesystem::path
  statsFilePath(const std::filesystem::path &worldDir,
                std::string_view dashedUuid);

  std::string saveJson() const;
  bool loadJson(std::string_view jsonText, std::string *outError = nullptr);

  void saveToFile(const std::filesystem::path &path) const;
  bool loadFromFile(const std::filesystem::path &path,
                    std::string *outError = nullptr);

private:
  using CategoryMap = std::map<std::string, std::int32_t>;
  std::array<CategoryMap, kStatCategoryCount> stats_{};
  std::set<std::pair<StatCategory, std::string>> dirty_;
};

} // namespace tuff
