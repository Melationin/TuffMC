#pragma once
/// @file effective_config.hpp
/// @brief 5 层配置合并解析与来源追踪（CLI > TUFF_* env > tuff.toml > server.properties > 26.1 默认值）。

#include "tuff/network/server_properties.hpp"
#include "tuff/server/cli/dialect.hpp"
#include "tuff/server/config/toml_lite.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::server::config {

enum class ConfigSource : std::uint8_t {
  Cli,
  Env,
  TuffToml,
  ServerProperties,
  BuiltinDefault,
};

std::string_view configSourceName(ConfigSource source) noexcept;

template <class T>
struct Setting {
  T value{};
  ConfigSource source = ConfigSource::BuiltinDefault;
  std::string origin = "builtin:26.1";
};

/// 环境变量查找回调；为空时默认读取进程 `std::getenv`。
using EnvLookupFn =
    std::function<std::optional<std::string>(std::string_view key)>;

struct EffectiveConfigInput {
  tuff::server::cli::CliDialect dialect =
      tuff::server::cli::CliDialect::Dedicated;
  std::optional<tuff::server::cli::DedicatedCliOptions> cli;
  std::optional<TuffTomlConfig> toml;
  std::optional<tuff::net::ServerProperties> serverProperties;
  /// 若 `eula.txt` 已解析出同意状态，可在此传入。
  std::optional<bool> eulaFileAgreed;
  std::optional<std::string> eulaFileOrigin;
  /// 测试或无副作用注入用环境变量表；若设置，则优先于 `envLookup` / `std::getenv`。
  std::optional<std::map<std::string, std::string>> envOverrides;
  EnvLookupFn envLookup;
};

struct EffectiveConfig {
  tuff::server::cli::CliDialect dialect =
      tuff::server::cli::CliDialect::Dedicated;

  // --- Vanilla 26.1 server.properties settings ---
  Setting<int> serverPort{25565, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> serverIp{"", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> maxPlayers{20, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> motd{"A Minecraft Server", ConfigSource::BuiltinDefault,
                            "builtin:26.1"};
  Setting<bool> onlineMode{true, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> viewDistance{10, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> simulationDistance{10, ConfigSource::BuiltinDefault,
                                  "builtin:26.1"};
  Setting<bool> whiteList{false, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> enforceWhitelist{false, ConfigSource::BuiltinDefault,
                                 "builtin:26.1"};
  Setting<tuff::Difficulty> difficulty{tuff::Difficulty::Easy,
                                       ConfigSource::BuiltinDefault,
                                       "builtin:26.1"};
  Setting<int> gamemode{0, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> pvp{true, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> allowFlight{false, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> spawnProtection{16, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> levelSeed{"", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> levelName{"world", ConfigSource::BuiltinDefault,
                                 "builtin:26.1"};
  Setting<bool> enableCommandBlock{false, ConfigSource::BuiltinDefault,
                                   "builtin:26.1"};
  Setting<int> networkCompressionThreshold{256, ConfigSource::BuiltinDefault,
                                           "builtin:26.1"};
  Setting<int> functionPermissionLevel{2, ConfigSource::BuiltinDefault,
                                       "builtin:26.1"};
  Setting<int> opPermissionLevel{4, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> enforceSecureProfile{true, ConfigSource::BuiltinDefault,
                                     "builtin:26.1"};

  // Recognized extra vanilla properties tracked for reporting/warnings
  Setting<bool> enableRcon{false, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> enableQuery{false, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> enableJmxMonitoring{false, ConfigSource::BuiltinDefault,
                                    "builtin:26.1"};
  Setting<bool> enableStatus{true, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> regionFileCompression{
      "deflate", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::int64_t> maxTickTime{60000, ConfigSource::BuiltinDefault,
                                    "builtin:26.1"};

  // --- Engine / tuff.toml settings ---
  Setting<std::string> assetsDir{"", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> backupsDir{"../backups", ConfigSource::BuiltinDefault,
                                  "builtin:26.1"};
  Setting<int> threadsWorldgen{0, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> threadsLight{1, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> threadsChunkIo{1, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> threadsNetwork{1, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> memoryAllocator{"jemalloc", ConfigSource::BuiltinDefault,
                                       "builtin:26.1"};
  Setting<std::string> storageRegionCompression{
      "inherit", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> preserveBlockStateNbt{false, ConfigSource::BuiltinDefault,
                                     "builtin:TuffMC"};
  Setting<std::int64_t> autosaveIntervalTicks{
      6000, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> storageFsync{"on-shutdown", ConfigSource::BuiltinDefault,
                                    "builtin:26.1"};
  Setting<bool> backupBeforeForceUpgrade{true, ConfigSource::BuiltinDefault,
                                         "builtin:26.1"};
  Setting<int> backupKeep{5, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<tuff::net::PropertiesWriteMode> propertiesWriteMode{
      tuff::net::PropertiesWriteMode::Preserve, ConfigSource::BuiltinDefault,
      "builtin:26.1"};
  Setting<std::string> unknownDatapackPolicy{
      "read-only", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> immediateMobRemoval{false, ConfigSource::BuiltinDefault, "builtin:tuff"};
  Setting<bool> safeMode{false, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> loggingLevel{"info", ConfigSource::BuiltinDefault,
                                    "builtin:26.1"};
  Setting<std::string> loggingDir{"logs", ConfigSource::BuiltinDefault,
                                  "builtin:26.1"};
  Setting<std::string> loggingRotate{"daily", ConfigSource::BuiltinDefault,
                                     "builtin:26.1"};
  Setting<bool> loggingCompress{true, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<int> loggingMaxFiles{30, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> loggingAsync{true, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::string> consoleColor{"auto", ConfigSource::BuiltinDefault,
                                    "builtin:26.1"};
  Setting<std::string> consoleLineEditing{"auto", ConfigSource::BuiltinDefault,
                                          "builtin:26.1"};
  Setting<std::string> consoleHistoryFile{
      ".tuff_console_history", ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<std::int64_t> watchdogMaxTickTimeMs{0, ConfigSource::BuiltinDefault,
                                              "builtin:26.1"};
  Setting<int> shutdownTimeoutS{60, ConfigSource::BuiltinDefault, "builtin:26.1"};

  // --- Runtime / EULA flags ---
  Setting<bool> eulaAccepted{false, ConfigSource::BuiltinDefault, "builtin:26.1"};
  Setting<bool> readOnly{false, ConfigSource::BuiltinDefault, "builtin:26.1"};

  // --- Diagnostics & metadata ---
  std::size_t propertiesKeyCount = 0;
  std::size_t propertiesUnknownCount = 0;
  bool hasTomlFile = false;
  std::vector<std::string> envOverrideNames;
  std::vector<std::string> cliOverrideNames;
  std::vector<std::string> warnings;

  /// 解析最终生效的看门狗单刻超时阈值（毫秒）：
  /// - `watchdog.max_tick_time_ms < 0` 强制关闭（返回 0）
  /// - `watchdog.max_tick_time_ms > 0` 覆盖 `server.properties` 的 `max-tick-time`
  /// - `watchdog.max_tick_time_ms == 0` 跟随 `server.properties` 的 `max-tick-time`（<= 0 时关闭）
  std::int64_t effectiveWatchdogMaxTickTimeMs() const noexcept;

  /// 将受管配置重建为 `ServerProperties`（用于运行时读取，CLI/env 覆盖不自动回写磁盘）。
  tuff::net::ServerProperties toServerProperties(
      const std::optional<tuff::net::ServerProperties> &base = std::nullopt) const;

  /// 生成 `/tuff config [key]` 报告文本（含来源与 origin）。
  std::string formatConfigReport(
      std::optional<std::string_view> filterKey = std::nullopt) const;

  /// 生成启动日志摘要行（对齐 §6.1 `Config: ...`）。
  std::string formatStartupSummary() const;
};

struct EffectiveConfigResult {
  bool ok = true;
  std::string error;
  EffectiveConfig config;
};

/// 根据 5 层优先级解析最终生效配置，并收集未实现原版键的 WARN 列表。
EffectiveConfigResult resolveEffectiveConfig(const EffectiveConfigInput &input);

/// 将原版键名转换为 `TUFF_<UPPER_KEY>` 环境变量名（`-`/`.` 转为 `_`）。
std::string vanillaKeyToEnvName(std::string_view vanillaKey);

/// 将 `tuff.toml` 的 `(section, key)` 转换为 `TUFF_<SECTION>_<KEY>` 环境变量名。
std::string tomlKeyToEnvName(std::string_view section, std::string_view key);

} // namespace tuff::server::config
