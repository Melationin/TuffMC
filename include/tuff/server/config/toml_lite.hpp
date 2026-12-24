#pragma once
/// @file toml_lite.hpp
/// @brief 零外部依赖轻量 TOML 子集解析器与 `tuff.toml` 校验/模板生成（对齐 §4.3）。

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace tuff::server::config {

using TomlValue = std::variant<std::string, std::int64_t, bool>;

struct TomlEntry {
  TomlValue value;
  int line = 0;       // 1-based line number
  std::string origin; // e.g. "tuff.toml:12"

  const std::string *asString() const noexcept {
    return std::get_if<std::string>(&value);
  }
  const std::int64_t *asInt() const noexcept {
    return std::get_if<std::int64_t>(&value);
  }
  const bool *asBool() const noexcept { return std::get_if<bool>(&value); }
};

struct TomlDocument {
  /// section -> (key -> TomlEntry); 顶层键使用空串 `""` 作为 section。
  std::map<std::string, std::map<std::string, TomlEntry>> sections;

  const TomlEntry *find(std::string_view section, std::string_view key) const;
};

struct TomlParseResult {
  bool ok = true;
  std::string error;
  TomlDocument doc;
};

struct TuffTomlConfig {
  std::optional<TomlEntry> configVersion;

  // [paths]
  std::optional<TomlEntry> pathsAssets;
  std::optional<TomlEntry> pathsBackups;

  // [threads]
  std::optional<TomlEntry> threadsWorldgen;
  std::optional<TomlEntry> threadsLight;
  std::optional<TomlEntry> threadsChunkIo;
  std::optional<TomlEntry> threadsNetwork;

  // [memory]
  std::optional<TomlEntry> memoryAllocator;

  // [storage]
  std::optional<TomlEntry> storageRegionCompression;
  std::optional<TomlEntry> storagePreserveBlockStateNbt;
  std::optional<TomlEntry> storageAutosaveIntervalTicks;
  std::optional<TomlEntry> storageFsync;

  // [backup]
  std::optional<TomlEntry> backupBeforeForceUpgrade;
  std::optional<TomlEntry> backupKeep;

  // [simulation]
  std::optional<TomlEntry> immediateMobRemoval;

  // [compat]
  std::optional<TomlEntry> compatPropertiesWriteMode;
  std::optional<TomlEntry> compatUnknownDatapackPolicy;
  std::optional<TomlEntry> compatSafeMode;

  // [logging]
  std::optional<TomlEntry> loggingLevel;
  std::optional<TomlEntry> loggingDir;
  std::optional<TomlEntry> loggingRotate;
  std::optional<TomlEntry> loggingCompress;
  std::optional<TomlEntry> loggingMaxFiles;
  std::optional<TomlEntry> loggingAsync;

  // [console]
  std::optional<TomlEntry> consoleColor;
  std::optional<TomlEntry> consoleLineEditing;
  std::optional<TomlEntry> consoleHistoryFile;

  // [watchdog]
  std::optional<TomlEntry> watchdogMaxTickTimeMs;

  // [shutdown]
  std::optional<TomlEntry> shutdownTimeoutS;

  TomlDocument raw;
};

struct TuffTomlLoadResult {
  bool ok = true;
  std::string error;
  std::vector<std::string> warnings;
  TuffTomlConfig config;
};

/// 解析轻量 TOML 子集（`[section]`、`key = string|int64|bool`、`#` 注释与行号）。
TomlParseResult parseTomlLite(std::string_view text,
                              std::string_view sourceLabel = "tuff.toml");

/// 生成 §4.3 默认 `tuff.toml` 模板文本（含 `[shutdown]`）。
std::string defaultTuffTomlTemplate();

/// 解析并校验 `tuff.toml`：拒绝原版 `server.properties` 键与未知 section，
/// 对有效 section 内的未知键给出 Levenshtein 拼写建议告警。
TuffTomlLoadResult parseTuffToml(std::string_view text,
                                 std::string_view sourceLabel = "tuff.toml");

/// 从磁盘读取 `tuff.toml`；若文件不存在则写入默认模板后解析返回。
TuffTomlLoadResult loadOrCreateTuffToml(const std::filesystem::path &path);

/// 仅从磁盘读取 `tuff.toml`（文件不存在时返回错误）。
TuffTomlLoadResult loadTuffToml(const std::filesystem::path &path);

/// 计算两个字符串间的 Levenshtein 编辑距离（用于配置键拼写建议）。
std::size_t levenshteinDistance(std::string_view a, std::string_view b);

} // namespace tuff::server::config
