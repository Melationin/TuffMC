#include "tuff/server/config/effective_config.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <unordered_set>

namespace tuff::server::config {
namespace {

std::string toUpperEnv(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char c : sv) {
    if (c == '-' || c == '.') {
      out.push_back('_');
    } else {
      out.push_back(
          static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
  }
  return out;
}

std::string toLowerAscii(std::string_view sv) {
  std::string out(sv);
  for (char &c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string trimAscii(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() &&
         std::isspace(static_cast<unsigned char>(sv[start]))) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

std::optional<bool> parseBoolStrict(std::string_view sv) {
  const std::string lower = toLowerAscii(trimAscii(sv));
  if (lower == "true")
    return true;
  if (lower == "false")
    return false;
  return std::nullopt;
}

std::optional<std::int64_t> parseInt64Strict(std::string_view sv) noexcept {
  const std::string trimmed = trimAscii(sv);
  if (trimmed.empty())
    return std::nullopt;
  std::size_t i = 0;
  bool negative = false;
  if (trimmed[i] == '-') {
    negative = true;
    ++i;
  } else if (trimmed[i] == '+') {
    ++i;
  }
  if (i >= trimmed.size())
    return std::nullopt;
  constexpr std::uint64_t kMaxPos =
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  constexpr std::uint64_t kMaxNeg = kMaxPos + 1ULL;
  const std::uint64_t limit = negative ? kMaxNeg : kMaxPos;
  std::uint64_t acc = 0;
  for (; i < trimmed.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(trimmed[i]);
    if (c < '0' || c > '9')
      return std::nullopt;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (acc > (limit - digit) / 10ULL)
      return std::nullopt;
    acc = acc * 10ULL + digit;
  }
  if (negative) {
    if (acc == kMaxNeg)
      return std::numeric_limits<std::int64_t>::min();
    return -static_cast<std::int64_t>(acc);
  }
  return static_cast<std::int64_t>(acc);
}

std::optional<int> parseIntInRange(std::string_view sv, int minVal,
                                   int maxVal) noexcept {
  const auto v = parseInt64Strict(sv);
  if (!v || *v < minVal || *v > maxVal)
    return std::nullopt;
  return static_cast<int>(*v);
}

std::optional<tuff::Difficulty> parseDifficultyStrict(std::string_view sv) {
  const std::string lower = toLowerAscii(trimAscii(sv));
  if (auto n = parseInt64Strict(lower)) {
    const int id = static_cast<int>(((*n % 4) + 4) % 4);
    return static_cast<tuff::Difficulty>(id);
  }
  if (lower == "peaceful")
    return tuff::Difficulty::Peaceful;
  if (lower == "easy")
    return tuff::Difficulty::Easy;
  if (lower == "normal")
    return tuff::Difficulty::Normal;
  if (lower == "hard")
    return tuff::Difficulty::Hard;
  return std::nullopt;
}

std::optional<int> parseGameModeStrict(std::string_view sv) {
  const std::string lower = toLowerAscii(trimAscii(sv));
  if (auto n = parseIntInRange(lower, 0, 3))
    return *n;
  if (lower == "survival")
    return 0;
  if (lower == "creative")
    return 1;
  if (lower == "adventure")
    return 2;
  if (lower == "spectator")
    return 3;
  return std::nullopt;
}

std::string_view gamemodeName(int mode) noexcept {
  switch (mode) {
  case 0:
    return "survival";
  case 1:
    return "creative";
  case 2:
    return "adventure";
  case 3:
    return "spectator";
  default:
    return "survival";
  }
}

std::string_view writeModeName(tuff::net::PropertiesWriteMode m) noexcept {
  return m == tuff::net::PropertiesWriteMode::Vanilla ? "vanilla" : "preserve";
}

std::string pathToUtf8(const std::filesystem::path &p) {
  const std::u8string u8 = p.u8string();
  return std::string(u8.begin(), u8.end());
}

std::map<std::string, int> extractPropertyLines(std::string_view text) {
  std::map<std::string, int> lines;
  std::vector<std::string> rawLines;
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t nl = text.find('\n', pos);
    std::string_view line = nl == std::string_view::npos
                                ? text.substr(pos)
                                : text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    rawLines.emplace_back(line);
    if (nl == std::string_view::npos)
      break;
    pos = nl + 1;
  }

  for (std::size_t li = 0; li < rawLines.size(); ++li) {
    const std::string &line = rawLines[li];
    std::size_t start = 0;
    while (start < line.size() &&
           (line[start] == ' ' || line[start] == '\t' || line[start] == '\f')) {
      ++start;
    }
    if (start == line.size() || line[start] == '#' || line[start] == '!')
      continue;
    const int startLine = static_cast<int>(li + 1);
    std::string logical = line.substr(start);
    while (!logical.empty()) {
      std::size_t backslashes = 0;
      for (std::size_t idx = logical.size(); idx > 0 && logical[idx - 1] == '\\';
           --idx) {
        ++backslashes;
      }
      if ((backslashes % 2) == 0 || li + 1 >= rawLines.size())
        break;
      logical.pop_back();
      const std::string &next = rawLines[++li];
      std::size_t nextStart = 0;
      while (nextStart < next.size() &&
             (next[nextStart] == ' ' || next[nextStart] == '\t' ||
              next[nextStart] == '\f')) {
        ++nextStart;
      }
      logical.append(next, nextStart, std::string::npos);
    }

    std::size_t keyEnd = 0;
    bool escaped = false;
    for (; keyEnd < logical.size(); ++keyEnd) {
      const char c = logical[keyEnd];
      if (escaped) {
        escaped = false;
        continue;
      }
      if (c == '\\') {
        escaped = true;
        continue;
      }
      if (c == '=' || c == ':' || c == ' ' || c == '\t' || c == '\f') {
        break;
      }
    }
    const std::string key = trimAscii(logical.substr(0, keyEnd));
    if (!key.empty())
      lines[key] = startLine;
  }
  return lines;
}

bool inAllowed(std::string_view val,
               std::initializer_list<std::string_view> allowed) {
  for (std::string_view item : allowed) {
    if (val == item)
      return true;
  }
  return false;
}

} // namespace

std::string_view configSourceName(ConfigSource source) noexcept {
  switch (source) {
  case ConfigSource::Cli:
    return "cli";
  case ConfigSource::Env:
    return "env";
  case ConfigSource::TuffToml:
    return "toml";
  case ConfigSource::ServerProperties:
    return "properties";
  case ConfigSource::BuiltinDefault:
    return "default";
  }
  return "default";
}

std::string vanillaKeyToEnvName(std::string_view vanillaKey) {
  return "TUFF_" + toUpperEnv(vanillaKey);
}

std::string tomlKeyToEnvName(std::string_view section, std::string_view key) {
  if (section.empty())
    return "TUFF_" + toUpperEnv(key);
  return "TUFF_" + toUpperEnv(section) + "_" + toUpperEnv(key);
}

std::int64_t EffectiveConfig::effectiveWatchdogMaxTickTimeMs() const noexcept {
  if (watchdogMaxTickTimeMs.value < 0)
    return 0;
  if (watchdogMaxTickTimeMs.value > 0)
    return watchdogMaxTickTimeMs.value;
  return maxTickTime.value > 0 ? maxTickTime.value : 0;
}

tuff::net::ServerProperties EffectiveConfig::toServerProperties(
    const std::optional<tuff::net::ServerProperties> &base) const {
  tuff::net::ServerProperties out =
      base.value_or(tuff::net::ServerProperties{});
  out.serverPort = serverPort.value;
  out.serverIp = serverIp.value;
  out.maxPlayers = maxPlayers.value;
  out.motd = motd.value;
  out.onlineMode = onlineMode.value;
  out.viewDistance = viewDistance.value;
  out.simulationDistance = simulationDistance.value;
  out.whiteList = whiteList.value;
  out.enforceWhitelist = enforceWhitelist.value;
  out.difficulty = difficulty.value;
  out.gamemode = gamemode.value;
  out.pvp = pvp.value;
  out.allowFlight = allowFlight.value;
  out.spawnProtection = spawnProtection.value;
  out.levelSeed = levelSeed.value;
  out.levelName = levelName.value;
  out.enableCommandBlock = enableCommandBlock.value;
  out.networkCompressionThreshold = networkCompressionThreshold.value;
  out.functionPermissionLevel = functionPermissionLevel.value;
  out.opPermissionLevel = opPermissionLevel.value;
  out.enforceSecureProfile = enforceSecureProfile.value;
  if (maxTickTime.source != ConfigSource::BuiltinDefault) {
    out.extraProperties["max-tick-time"] = std::to_string(maxTickTime.value);
  }
  return out;
}

std::string EffectiveConfig::formatConfigReport(
    std::optional<std::string_view> filterKey) const {
  struct ReportRow {
    std::string_view key;
    std::string value;
    ConfigSource source;
    std::string origin;
  };

  auto fmtBool = [](bool b) -> std::string { return b ? "true" : "false"; };
  auto pushRow = [&](std::vector<ReportRow> &rows, std::string_view key,
                     std::string val, ConfigSource src,
                     const std::string &orig) {
    rows.push_back(ReportRow{key, std::move(val), src, orig});
  };

  std::vector<ReportRow> rows;
  rows.reserve(56);

  pushRow(rows, "server-port", std::to_string(serverPort.value),
          serverPort.source, serverPort.origin);
  pushRow(rows, "server-ip", serverIp.value, serverIp.source, serverIp.origin);
  pushRow(rows, "max-players", std::to_string(maxPlayers.value),
          maxPlayers.source, maxPlayers.origin);
  pushRow(rows, "motd", motd.value, motd.source, motd.origin);
  pushRow(rows, "online-mode", fmtBool(onlineMode.value), onlineMode.source,
          onlineMode.origin);
  pushRow(rows, "view-distance", std::to_string(viewDistance.value),
          viewDistance.source, viewDistance.origin);
  pushRow(rows, "simulation-distance", std::to_string(simulationDistance.value),
          simulationDistance.source, simulationDistance.origin);
  pushRow(rows, "white-list", fmtBool(whiteList.value), whiteList.source,
          whiteList.origin);
  pushRow(rows, "enforce-whitelist", fmtBool(enforceWhitelist.value),
          enforceWhitelist.source, enforceWhitelist.origin);
  pushRow(rows, "difficulty", std::string(tuff::difficultyName(difficulty.value)),
          difficulty.source, difficulty.origin);
  pushRow(rows, "gamemode", std::string(gamemodeName(gamemode.value)),
          gamemode.source, gamemode.origin);
  pushRow(rows, "pvp", fmtBool(pvp.value), pvp.source, pvp.origin);
  pushRow(rows, "allow-flight", fmtBool(allowFlight.value), allowFlight.source,
          allowFlight.origin);
  pushRow(rows, "spawn-protection", std::to_string(spawnProtection.value),
          spawnProtection.source, spawnProtection.origin);
  pushRow(rows, "level-seed", levelSeed.value, levelSeed.source,
          levelSeed.origin);
  pushRow(rows, "level-name", levelName.value, levelName.source,
          levelName.origin);
  pushRow(rows, "enable-command-block", fmtBool(enableCommandBlock.value),
          enableCommandBlock.source, enableCommandBlock.origin);
  pushRow(rows, "network-compression-threshold",
          std::to_string(networkCompressionThreshold.value),
          networkCompressionThreshold.source,
          networkCompressionThreshold.origin);
  pushRow(rows, "function-permission-level",
          std::to_string(functionPermissionLevel.value),
          functionPermissionLevel.source, functionPermissionLevel.origin);
  pushRow(rows, "op-permission-level", std::to_string(opPermissionLevel.value),
          opPermissionLevel.source, opPermissionLevel.origin);
  pushRow(rows, "enforce-secure-profile", fmtBool(enforceSecureProfile.value),
          enforceSecureProfile.source, enforceSecureProfile.origin);
  pushRow(rows, "region-file-compression", regionFileCompression.value,
          regionFileCompression.source, regionFileCompression.origin);
  pushRow(rows, "max-tick-time", std::to_string(maxTickTime.value),
          maxTickTime.source, maxTickTime.origin);

  pushRow(rows, "paths.assets", assetsDir.value, assetsDir.source,
          assetsDir.origin);
  pushRow(rows, "paths.backups", backupsDir.value, backupsDir.source,
          backupsDir.origin);
  pushRow(rows, "threads.worldgen", std::to_string(threadsWorldgen.value),
          threadsWorldgen.source, threadsWorldgen.origin);
  pushRow(rows, "threads.light", std::to_string(threadsLight.value),
          threadsLight.source, threadsLight.origin);
  pushRow(rows, "threads.chunk_io", std::to_string(threadsChunkIo.value),
          threadsChunkIo.source, threadsChunkIo.origin);
  pushRow(rows, "threads.network", std::to_string(threadsNetwork.value),
          threadsNetwork.source, threadsNetwork.origin);
  pushRow(rows, "memory.allocator", memoryAllocator.value,
          memoryAllocator.source, memoryAllocator.origin);
  pushRow(rows, "storage.region_compression", storageRegionCompression.value,
          storageRegionCompression.source, storageRegionCompression.origin);
  pushRow(rows, "storage.preserve_block_state_nbt", fmtBool(preserveBlockStateNbt.value),
          preserveBlockStateNbt.source, preserveBlockStateNbt.origin);
  pushRow(rows, "storage.autosave_interval_ticks",
          std::to_string(autosaveIntervalTicks.value),
          autosaveIntervalTicks.source, autosaveIntervalTicks.origin);
  pushRow(rows, "storage.fsync", storageFsync.value, storageFsync.source,
          storageFsync.origin);
  pushRow(rows, "backup.before_force_upgrade",
          fmtBool(backupBeforeForceUpgrade.value),
          backupBeforeForceUpgrade.source, backupBeforeForceUpgrade.origin);
  pushRow(rows, "backup.keep", std::to_string(backupKeep.value),
          backupKeep.source, backupKeep.origin);
  pushRow(rows, "compat.properties_write_mode",
          std::string(writeModeName(propertiesWriteMode.value)),
          propertiesWriteMode.source, propertiesWriteMode.origin);
  pushRow(rows, "compat.unknown_datapack_policy", unknownDatapackPolicy.value,
          unknownDatapackPolicy.source, unknownDatapackPolicy.origin);
  pushRow(rows, "simulation.immediate_mob_removal",
          fmtBool(immediateMobRemoval.value), immediateMobRemoval.source,
          immediateMobRemoval.origin);
  pushRow(rows, "compat.safe_mode", fmtBool(safeMode.value), safeMode.source,
          safeMode.origin);
  pushRow(rows, "logging.level", loggingLevel.value, loggingLevel.source,
          loggingLevel.origin);
  pushRow(rows, "logging.dir", loggingDir.value, loggingDir.source,
          loggingDir.origin);
  pushRow(rows, "logging.rotate", loggingRotate.value, loggingRotate.source,
          loggingRotate.origin);
  pushRow(rows, "logging.compress", fmtBool(loggingCompress.value),
          loggingCompress.source, loggingCompress.origin);
  pushRow(rows, "logging.max_files", std::to_string(loggingMaxFiles.value),
          loggingMaxFiles.source, loggingMaxFiles.origin);
  pushRow(rows, "logging.async", fmtBool(loggingAsync.value),
          loggingAsync.source, loggingAsync.origin);
  pushRow(rows, "console.color", consoleColor.value, consoleColor.source,
          consoleColor.origin);
  pushRow(rows, "console.line_editing", consoleLineEditing.value,
          consoleLineEditing.source, consoleLineEditing.origin);
  pushRow(rows, "console.history_file", consoleHistoryFile.value,
          consoleHistoryFile.source, consoleHistoryFile.origin);
  pushRow(rows, "watchdog.max_tick_time_ms",
          std::to_string(watchdogMaxTickTimeMs.value),
          watchdogMaxTickTimeMs.source, watchdogMaxTickTimeMs.origin);
  pushRow(rows, "shutdown.timeout_s", std::to_string(shutdownTimeoutS.value),
          shutdownTimeoutS.source, shutdownTimeoutS.origin);
  pushRow(rows, "eula", fmtBool(eulaAccepted.value), eulaAccepted.source,
          eulaAccepted.origin);
  pushRow(rows, "read-only", fmtBool(readOnly.value), readOnly.source,
          readOnly.origin);

  auto formatLine = [](const ReportRow &r) -> std::string {
    std::ostringstream line;
    line << r.key << " = " << r.value << "  (";
    if (r.source == ConfigSource::BuiltinDefault) {
      line << r.origin;
    } else {
      line << configSourceName(r.source) << " " << r.origin;
    }
    line << ")\n";
    return line.str();
  };

  std::ostringstream out;
  if (filterKey.has_value()) {
    for (const ReportRow &r : rows) {
      if (r.key == *filterKey) {
        out << formatLine(r);
        return out.str();
      }
    }
    out << "Unknown config key: " << *filterKey << "\n";
    return out.str();
  }

  for (const ReportRow &r : rows) {
    out << formatLine(r);
  }
  return out.str();
}

std::string EffectiveConfig::formatStartupSummary() const {
  std::ostringstream out;
  out << "Config: server.properties (" << propertiesKeyCount << " keys";
  if (propertiesUnknownCount > 0) {
    out << ", " << propertiesUnknownCount << " unknown kept";
  }
  out << ")";
  if (hasTomlFile) {
    out << ", tuff.toml";
  }
  if (!envOverrideNames.empty()) {
    out << ", " << envOverrideNames.size() << " env override"
        << (envOverrideNames.size() == 1 ? "" : "s") << " (";
    for (std::size_t i = 0; i < envOverrideNames.size(); ++i) {
      if (i > 0)
        out << ", ";
      out << envOverrideNames[i];
    }
    out << ")";
  }
  if (!cliOverrideNames.empty()) {
    out << ", " << cliOverrideNames.size() << " cli override"
        << (cliOverrideNames.size() == 1 ? "" : "s") << " (";
    for (std::size_t i = 0; i < cliOverrideNames.size(); ++i) {
      if (i > 0)
        out << ", ";
      out << cliOverrideNames[i];
    }
    out << ")";
  }
  return out.str();
}

EffectiveConfigResult resolveEffectiveConfig(const EffectiveConfigInput &input) {
  EffectiveConfigResult res;
  EffectiveConfig &cfg = res.config;
  cfg.dialect = input.dialect;

  // §4.1: Dev dialect preserves legacy defaults when no server.properties is passed.
  if (input.dialect == tuff::server::cli::CliDialect::Dev) {
    cfg.serverIp = {"127.0.0.1", ConfigSource::BuiltinDefault, "builtin:dev"};
    cfg.gamemode = {1, ConfigSource::BuiltinDefault, "builtin:dev"};
    cfg.enableCommandBlock = {true, ConfigSource::BuiltinDefault, "builtin:dev"};
    cfg.enforceSecureProfile = {false, ConfigSource::BuiltinDefault,
                                "builtin:dev"};
  }

  auto lookupEnv = [&](std::string_view name) -> std::optional<std::string> {
    if (input.envOverrides.has_value()) {
      auto it = input.envOverrides->find(std::string(name));
      if (it != input.envOverrides->end())
        return it->second;
      return std::nullopt;
    }
    if (input.envLookup)
      return input.envLookup(name);
    const std::string keyStr(name);
    const char *val = std::getenv(keyStr.c_str());
    if (val != nullptr)
      return std::string(val);
    return std::nullopt;
  };

  // Determine explicit keys & lines from server.properties
  std::map<std::string, std::string> rawProps;
  std::map<std::string, int> propLines;
  if (input.serverProperties.has_value()) {
    const auto &sp = *input.serverProperties;
    if (sp.sourceText.has_value()) {
      rawProps = tuff::net::parseJavaProperties(*sp.sourceText);
      propLines = extractPropertyLines(*sp.sourceText);
    } else {
      rawProps = sp.toRawMap();
    }
    cfg.propertiesKeyCount = rawProps.size();
    cfg.propertiesUnknownCount = sp.extraProperties.size();
  }

  auto propOrigin = [&](std::string_view key) -> std::string {
    auto it = propLines.find(std::string(key));
    if (it != propLines.end())
      return "server.properties:" + std::to_string(it->second);
    return "server.properties";
  };

  auto hasProp = [&](std::string_view key) -> bool {
    return rawProps.find(std::string(key)) != rawProps.end();
  };

  auto fail = [&](std::string msg) -> EffectiveConfigResult {
    res.ok = false;
    res.error = std::move(msg);
    return res;
  };

  // --- Layer 4: server.properties ---
  if (input.serverProperties.has_value()) {
    const auto &sp = *input.serverProperties;
    if (hasProp("server-port"))
      cfg.serverPort = {sp.serverPort, ConfigSource::ServerProperties,
                        propOrigin("server-port")};
    if (hasProp("server-ip"))
      cfg.serverIp = {sp.serverIp, ConfigSource::ServerProperties,
                      propOrigin("server-ip")};
    if (hasProp("max-players"))
      cfg.maxPlayers = {sp.maxPlayers, ConfigSource::ServerProperties,
                        propOrigin("max-players")};
    if (hasProp("motd"))
      cfg.motd = {sp.motd, ConfigSource::ServerProperties, propOrigin("motd")};
    if (hasProp("online-mode"))
      cfg.onlineMode = {sp.onlineMode, ConfigSource::ServerProperties,
                        propOrigin("online-mode")};
    if (hasProp("view-distance"))
      cfg.viewDistance = {sp.viewDistance, ConfigSource::ServerProperties,
                          propOrigin("view-distance")};
    if (hasProp("simulation-distance"))
      cfg.simulationDistance = {sp.simulationDistance,
                                ConfigSource::ServerProperties,
                                propOrigin("simulation-distance")};
    if (hasProp("white-list"))
      cfg.whiteList = {sp.whiteList, ConfigSource::ServerProperties,
                       propOrigin("white-list")};
    if (hasProp("enforce-whitelist"))
      cfg.enforceWhitelist = {sp.enforceWhitelist, ConfigSource::ServerProperties,
                              propOrigin("enforce-whitelist")};
    if (hasProp("difficulty"))
      cfg.difficulty = {sp.difficulty, ConfigSource::ServerProperties,
                        propOrigin("difficulty")};
    if (hasProp("gamemode"))
      cfg.gamemode = {sp.gamemode, ConfigSource::ServerProperties,
                      propOrigin("gamemode")};
    if (hasProp("pvp"))
      cfg.pvp = {sp.pvp, ConfigSource::ServerProperties, propOrigin("pvp")};
    if (hasProp("allow-flight"))
      cfg.allowFlight = {sp.allowFlight, ConfigSource::ServerProperties,
                         propOrigin("allow-flight")};
    if (hasProp("spawn-protection"))
      cfg.spawnProtection = {sp.spawnProtection, ConfigSource::ServerProperties,
                             propOrigin("spawn-protection")};
    if (hasProp("level-seed"))
      cfg.levelSeed = {sp.levelSeed, ConfigSource::ServerProperties,
                       propOrigin("level-seed")};
    if (hasProp("level-name"))
      cfg.levelName = {sp.levelName, ConfigSource::ServerProperties,
                       propOrigin("level-name")};
    if (hasProp("enable-command-block"))
      cfg.enableCommandBlock = {sp.enableCommandBlock,
                                ConfigSource::ServerProperties,
                                propOrigin("enable-command-block")};
    if (hasProp("network-compression-threshold"))
      cfg.networkCompressionThreshold = {
          sp.networkCompressionThreshold, ConfigSource::ServerProperties,
          propOrigin("network-compression-threshold")};
    if (hasProp("function-permission-level"))
      cfg.functionPermissionLevel = {sp.functionPermissionLevel,
                                     ConfigSource::ServerProperties,
                                     propOrigin("function-permission-level")};
    if (hasProp("op-permission-level"))
      cfg.opPermissionLevel = {sp.opPermissionLevel,
                               ConfigSource::ServerProperties,
                               propOrigin("op-permission-level")};
    if (hasProp("enforce-secure-profile"))
      cfg.enforceSecureProfile = {sp.enforceSecureProfile,
                                  ConfigSource::ServerProperties,
                                  propOrigin("enforce-secure-profile")};

    if (auto it = rawProps.find("enable-rcon"); it != rawProps.end()) {
      if (auto b = parseBoolStrict(it->second))
        cfg.enableRcon = {*b, ConfigSource::ServerProperties,
                          propOrigin("enable-rcon")};
    }
    if (auto it = rawProps.find("enable-query"); it != rawProps.end()) {
      if (auto b = parseBoolStrict(it->second))
        cfg.enableQuery = {*b, ConfigSource::ServerProperties,
                           propOrigin("enable-query")};
    }
    if (auto it = rawProps.find("enable-jmx-monitoring"); it != rawProps.end()) {
      if (auto b = parseBoolStrict(it->second))
        cfg.enableJmxMonitoring = {*b, ConfigSource::ServerProperties,
                                   propOrigin("enable-jmx-monitoring")};
    }
    if (auto it = rawProps.find("enable-status"); it != rawProps.end()) {
      if (auto b = parseBoolStrict(it->second))
        cfg.enableStatus = {*b, ConfigSource::ServerProperties,
                            propOrigin("enable-status")};
    }
    if (auto it = rawProps.find("region-file-compression");
        it != rawProps.end() && !it->second.empty()) {
      cfg.regionFileCompression = {it->second, ConfigSource::ServerProperties,
                                   propOrigin("region-file-compression")};
    }
    if (auto it = rawProps.find("max-tick-time"); it != rawProps.end()) {
      if (auto n = parseInt64Strict(it->second))
        cfg.maxTickTime = {*n, ConfigSource::ServerProperties,
                           propOrigin("max-tick-time")};
    }
  }

  // --- Layer 3: tuff.toml ---
  if (input.toml.has_value()) {
    cfg.hasTomlFile = true;
    const auto &t = *input.toml;
    auto applyTomlStr = [&](const std::optional<TomlEntry> &e,
                            Setting<std::string> &dst) {
      if (e && e->asString())
        dst = {*e->asString(), ConfigSource::TuffToml, e->origin};
    };
    auto applyTomlInt = [&](const std::optional<TomlEntry> &e,
                            Setting<int> &dst) {
      if (e && e->asInt())
        dst = {static_cast<int>(*e->asInt()), ConfigSource::TuffToml,
               e->origin};
    };
    auto applyTomlI64 = [&](const std::optional<TomlEntry> &e,
                            Setting<std::int64_t> &dst) {
      if (e && e->asInt())
        dst = {*e->asInt(), ConfigSource::TuffToml, e->origin};
    };
    auto applyTomlBool = [&](const std::optional<TomlEntry> &e,
                             Setting<bool> &dst) {
      if (e && e->asBool())
        dst = {*e->asBool(), ConfigSource::TuffToml, e->origin};
    };

    if (t.pathsAssets && t.pathsAssets->asString() &&
        !t.pathsAssets->asString()->empty()) {
      cfg.assetsDir = {*t.pathsAssets->asString(), ConfigSource::TuffToml,
                       t.pathsAssets->origin};
    }
    applyTomlStr(t.pathsBackups, cfg.backupsDir);
    applyTomlInt(t.threadsWorldgen, cfg.threadsWorldgen);
    applyTomlInt(t.threadsLight, cfg.threadsLight);
    applyTomlInt(t.threadsChunkIo, cfg.threadsChunkIo);
    applyTomlInt(t.threadsNetwork, cfg.threadsNetwork);
    applyTomlStr(t.memoryAllocator, cfg.memoryAllocator);
    applyTomlStr(t.storageRegionCompression, cfg.storageRegionCompression);
    applyTomlBool(t.storagePreserveBlockStateNbt, cfg.preserveBlockStateNbt);
    applyTomlI64(t.storageAutosaveIntervalTicks, cfg.autosaveIntervalTicks);
    applyTomlStr(t.storageFsync, cfg.storageFsync);
    applyTomlBool(t.backupBeforeForceUpgrade, cfg.backupBeforeForceUpgrade);
    applyTomlInt(t.backupKeep, cfg.backupKeep);
    if (t.compatPropertiesWriteMode &&
        t.compatPropertiesWriteMode->asString()) {
      const auto mode = (*t.compatPropertiesWriteMode->asString() == "vanilla")
                            ? tuff::net::PropertiesWriteMode::Vanilla
                            : tuff::net::PropertiesWriteMode::Preserve;
      cfg.propertiesWriteMode = {mode, ConfigSource::TuffToml,
                                 t.compatPropertiesWriteMode->origin};
    }
    applyTomlStr(t.compatUnknownDatapackPolicy, cfg.unknownDatapackPolicy);
    applyTomlBool(t.immediateMobRemoval, cfg.immediateMobRemoval);
    applyTomlBool(t.compatSafeMode, cfg.safeMode);
    applyTomlStr(t.loggingLevel, cfg.loggingLevel);
    applyTomlStr(t.loggingDir, cfg.loggingDir);
    applyTomlStr(t.loggingRotate, cfg.loggingRotate);
    applyTomlBool(t.loggingCompress, cfg.loggingCompress);
    applyTomlInt(t.loggingMaxFiles, cfg.loggingMaxFiles);
    applyTomlBool(t.loggingAsync, cfg.loggingAsync);
    applyTomlStr(t.consoleColor, cfg.consoleColor);
    applyTomlStr(t.consoleLineEditing, cfg.consoleLineEditing);
    applyTomlStr(t.consoleHistoryFile, cfg.consoleHistoryFile);
    applyTomlI64(t.watchdogMaxTickTimeMs, cfg.watchdogMaxTickTimeMs);
    applyTomlInt(t.shutdownTimeoutS, cfg.shutdownTimeoutS);
  }

  // --- EULA file (below env/CLI) ---
  if (input.eulaFileAgreed.has_value() && *input.eulaFileAgreed) {
    cfg.eulaAccepted = {true, ConfigSource::ServerProperties,
                        input.eulaFileOrigin.value_or("eula.txt")};
  }

  // --- Layer 2: TUFF_* environment variables ---
  auto recordEnv = [&](std::string envName) {
    cfg.envOverrideNames.push_back(std::move(envName));
  };

  auto applyEnvInt = [&](std::string_view key, int minVal, int maxVal,
                         Setting<int> &dst) -> bool {
    const std::string env = vanillaKeyToEnvName(key);
    if (auto raw = lookupEnv(env)) {
      const auto parsed = parseIntInRange(*raw, minVal, maxVal);
      if (!parsed) {
        res.error = "error: invalid integer in env " + env + "='" + *raw + "'";
        return false;
      }
      dst = {*parsed, ConfigSource::Env, env};
      recordEnv(env);
    }
    return true;
  };
  auto applyEnvBool = [&](std::string_view key, Setting<bool> &dst) -> bool {
    const std::string env = vanillaKeyToEnvName(key);
    if (auto raw = lookupEnv(env)) {
      const auto parsed = parseBoolStrict(*raw);
      if (!parsed) {
        res.error = "error: invalid boolean in env " + env + "='" + *raw + "'";
        return false;
      }
      dst = {*parsed, ConfigSource::Env, env};
      recordEnv(env);
    }
    return true;
  };
  auto applyEnvStr = [&](std::string_view key, Setting<std::string> &dst,
                         bool rejectEmpty = false) -> bool {
    const std::string env = vanillaKeyToEnvName(key);
    if (auto raw = lookupEnv(env)) {
      if (rejectEmpty && raw->empty()) {
        res.error = "error: env " + env + " must not be empty";
        return false;
      }
      dst = {*raw, ConfigSource::Env, env};
      recordEnv(env);
    }
    return true;
  };

  if (!applyEnvInt("server-port", 0, 65535, cfg.serverPort) ||
      !applyEnvStr("server-ip", cfg.serverIp) ||
      !applyEnvInt("max-players", 0, 1000000, cfg.maxPlayers) ||
      !applyEnvStr("motd", cfg.motd) ||
      !applyEnvBool("online-mode", cfg.onlineMode) ||
      !applyEnvInt("view-distance", 2, 32, cfg.viewDistance) ||
      !applyEnvInt("simulation-distance", 2, 32, cfg.simulationDistance) ||
      !applyEnvBool("white-list", cfg.whiteList) ||
      !applyEnvBool("enforce-whitelist", cfg.enforceWhitelist) ||
      !applyEnvBool("pvp", cfg.pvp) ||
      !applyEnvBool("allow-flight", cfg.allowFlight) ||
      !applyEnvInt("spawn-protection", 0, 1000000, cfg.spawnProtection) ||
      !applyEnvStr("level-seed", cfg.levelSeed) ||
      !applyEnvStr("level-name", cfg.levelName, /*rejectEmpty=*/true) ||
      !applyEnvBool("enable-command-block", cfg.enableCommandBlock) ||
      !applyEnvInt("network-compression-threshold", -1, 1048576,
                   cfg.networkCompressionThreshold) ||
      !applyEnvInt("function-permission-level", 1, 4,
                   cfg.functionPermissionLevel) ||
      !applyEnvInt("op-permission-level", 0, 4, cfg.opPermissionLevel) ||
      !applyEnvBool("enforce-secure-profile", cfg.enforceSecureProfile) ||
      !applyEnvBool("enable-rcon", cfg.enableRcon) ||
      !applyEnvBool("enable-query", cfg.enableQuery) ||
      !applyEnvBool("enable-jmx-monitoring", cfg.enableJmxMonitoring) ||
      !applyEnvBool("enable-status", cfg.enableStatus) ||
      !applyEnvStr("region-file-compression", cfg.regionFileCompression, true)) {
    res.ok = false;
    return res;
  }

  if (auto raw = lookupEnv("TUFF_DIFFICULTY")) {
    const auto d = parseDifficultyStrict(*raw);
    if (!d)
      return fail("error: invalid difficulty in env TUFF_DIFFICULTY='" + *raw +
                  "'");
    cfg.difficulty = {*d, ConfigSource::Env, "TUFF_DIFFICULTY"};
    recordEnv("TUFF_DIFFICULTY");
  }
  if (auto raw = lookupEnv("TUFF_GAMEMODE")) {
    const auto g = parseGameModeStrict(*raw);
    if (!g)
      return fail("error: invalid gamemode in env TUFF_GAMEMODE='" + *raw +
                  "'");
    cfg.gamemode = {*g, ConfigSource::Env, "TUFF_GAMEMODE"};
    recordEnv("TUFF_GAMEMODE");
  }
  if (auto raw = lookupEnv("TUFF_MAX_TICK_TIME")) {
    const auto n = parseInt64Strict(*raw);
    if (!n)
      return fail("error: invalid int64 in env TUFF_MAX_TICK_TIME='" + *raw +
                  "'");
    cfg.maxTickTime = {*n, ConfigSource::Env, "TUFF_MAX_TICK_TIME"};
    recordEnv("TUFF_MAX_TICK_TIME");
  }

  // TOML-domain env vars: TUFF_<SECTION>_<KEY> (+ TUFF_ASSETS_DIR & TUFF_EULA)
  if (auto raw = lookupEnv("TUFF_ASSETS_DIR")) {
    cfg.assetsDir = {*raw, ConfigSource::Env, "TUFF_ASSETS_DIR"};
    recordEnv("TUFF_ASSETS_DIR");
  } else if (auto raw2 = lookupEnv("TUFF_PATHS_ASSETS")) {
    cfg.assetsDir = {*raw2, ConfigSource::Env, "TUFF_PATHS_ASSETS"};
    recordEnv("TUFF_PATHS_ASSETS");
  }
  if (auto raw = lookupEnv("TUFF_PATHS_BACKUPS")) {
    cfg.backupsDir = {*raw, ConfigSource::Env, "TUFF_PATHS_BACKUPS"};
    recordEnv("TUFF_PATHS_BACKUPS");
  }

  auto applyTomlEnvInt = [&](std::string_view sec, std::string_view key,
                             int minVal, int maxVal,
                             Setting<int> &dst) -> bool {
    const std::string env = tomlKeyToEnvName(sec, key);
    if (auto raw = lookupEnv(env)) {
      const auto parsed = parseIntInRange(*raw, minVal, maxVal);
      if (!parsed) {
        res.error = "error: invalid integer in env " + env + "='" + *raw + "'";
        return false;
      }
      dst = {*parsed, ConfigSource::Env, env};
      recordEnv(env);
    }
    return true;
  };
  auto applyTomlEnvBool = [&](std::string_view sec, std::string_view key,
                              Setting<bool> &dst) -> bool {
    const std::string env = tomlKeyToEnvName(sec, key);
    if (auto raw = lookupEnv(env)) {
      const auto parsed = parseBoolStrict(*raw);
      if (!parsed) {
        res.error = "error: invalid boolean in env " + env + "='" + *raw + "'";
        return false;
      }
      dst = {*parsed, ConfigSource::Env, env};
      recordEnv(env);
    }
    return true;
  };
  auto applyTomlEnvEnum = [&](std::string_view sec, std::string_view key,
                              std::initializer_list<std::string_view> allowed,
                              Setting<std::string> &dst) -> bool {
    const std::string env = tomlKeyToEnvName(sec, key);
    if (auto raw = lookupEnv(env)) {
      if (!inAllowed(*raw, allowed)) {
        res.error = "error: invalid value in env " + env + "='" + *raw + "'";
        return false;
      }
      dst = {*raw, ConfigSource::Env, env};
      recordEnv(env);
    }
    return true;
  };

  if (!applyTomlEnvInt("threads", "worldgen", 0, 256, cfg.threadsWorldgen) ||
      !applyTomlEnvInt("threads", "light", 1, 64, cfg.threadsLight) ||
      !applyTomlEnvInt("threads", "chunk_io", 1, 64, cfg.threadsChunkIo) ||
      !applyTomlEnvInt("threads", "network", 1, 64, cfg.threadsNetwork) ||
      !applyTomlEnvEnum("memory", "allocator",
                        {"jemalloc", "mimalloc", "system"},
                        cfg.memoryAllocator) ||
      !applyTomlEnvEnum("storage", "region_compression",
                        {"inherit", "deflate", "lz4", "none"},
                        cfg.storageRegionCompression) ||
      !applyTomlEnvBool("storage", "preserve_block_state_nbt",
                        cfg.preserveBlockStateNbt) ||
      !applyTomlEnvEnum("storage", "fsync",
                        {"always", "on-shutdown", "never"}, cfg.storageFsync) ||
      !applyTomlEnvBool("backup", "before_force_upgrade",
                        cfg.backupBeforeForceUpgrade) ||
      !applyTomlEnvInt("backup", "keep", 0, 10000, cfg.backupKeep) ||
      !applyTomlEnvEnum("compat", "unknown_datapack_policy",
                        {"read-only", "refuse"}, cfg.unknownDatapackPolicy) ||
      !applyTomlEnvBool("simulation", "immediate_mob_removal",
                        cfg.immediateMobRemoval) ||
      !applyTomlEnvBool("compat", "safe_mode", cfg.safeMode) ||
      !applyTomlEnvEnum("logging", "level",
                        {"trace", "debug", "info", "warn", "error"},
                        cfg.loggingLevel) ||
      !applyTomlEnvEnum("logging", "rotate", {"daily", "none"},
                        cfg.loggingRotate) ||
      !applyTomlEnvBool("logging", "compress", cfg.loggingCompress) ||
      !applyTomlEnvInt("logging", "max_files", 0, 10000, cfg.loggingMaxFiles) ||
      !applyTomlEnvBool("logging", "async", cfg.loggingAsync) ||
      !applyTomlEnvEnum("console", "color", {"auto", "always", "never"},
                        cfg.consoleColor) ||
      !applyTomlEnvEnum("console", "line_editing", {"auto", "on", "off"},
                        cfg.consoleLineEditing) ||
      !applyTomlEnvInt("shutdown", "timeout_s", 1, 86400, cfg.shutdownTimeoutS)) {
    res.ok = false;
    return res;
  }

  if (auto raw = lookupEnv("TUFF_STORAGE_AUTOSAVE_INTERVAL_TICKS")) {
    const auto n = parseInt64Strict(*raw);
    if (!n || *n < 0)
      return fail(
          "error: invalid autosave_interval_ticks in env "
          "TUFF_STORAGE_AUTOSAVE_INTERVAL_TICKS");
    cfg.autosaveIntervalTicks = {*n, ConfigSource::Env,
                                 "TUFF_STORAGE_AUTOSAVE_INTERVAL_TICKS"};
    recordEnv("TUFF_STORAGE_AUTOSAVE_INTERVAL_TICKS");
  }
  if (auto raw = lookupEnv("TUFF_COMPAT_PROPERTIES_WRITE_MODE")) {
    if (*raw == "preserve") {
      cfg.propertiesWriteMode = {tuff::net::PropertiesWriteMode::Preserve,
                                 ConfigSource::Env,
                                 "TUFF_COMPAT_PROPERTIES_WRITE_MODE"};
    } else if (*raw == "vanilla") {
      cfg.propertiesWriteMode = {tuff::net::PropertiesWriteMode::Vanilla,
                                 ConfigSource::Env,
                                 "TUFF_COMPAT_PROPERTIES_WRITE_MODE"};
    } else {
      return fail("error: invalid mode in env "
                  "TUFF_COMPAT_PROPERTIES_WRITE_MODE='" +
                  *raw + "'");
    }
    recordEnv("TUFF_COMPAT_PROPERTIES_WRITE_MODE");
  }
  if (auto raw = lookupEnv("TUFF_LOGGING_DIR")) {
    cfg.loggingDir = {*raw, ConfigSource::Env, "TUFF_LOGGING_DIR"};
    recordEnv("TUFF_LOGGING_DIR");
  }
  if (auto raw = lookupEnv("TUFF_CONSOLE_HISTORY_FILE")) {
    cfg.consoleHistoryFile = {*raw, ConfigSource::Env,
                              "TUFF_CONSOLE_HISTORY_FILE"};
    recordEnv("TUFF_CONSOLE_HISTORY_FILE");
  }
  if (auto raw = lookupEnv("TUFF_WATCHDOG_MAX_TICK_TIME_MS")) {
    const auto n = parseInt64Strict(*raw);
    if (!n || *n < -1)
      return fail("error: invalid value in env TUFF_WATCHDOG_MAX_TICK_TIME_MS");
    cfg.watchdogMaxTickTimeMs = {*n, ConfigSource::Env,
                                 "TUFF_WATCHDOG_MAX_TICK_TIME_MS"};
    recordEnv("TUFF_WATCHDOG_MAX_TICK_TIME_MS");
  }
  if (auto raw = lookupEnv("TUFF_EULA")) {
    const auto b = parseBoolStrict(*raw);
    if (!b)
      return fail("error: invalid boolean in env TUFF_EULA='" + *raw + "'");
    cfg.eulaAccepted = {*b, ConfigSource::Env, "TUFF_EULA"};
    recordEnv("TUFF_EULA");
  }

  // --- Layer 1: CLI overrides ---
  if (input.cli.has_value()) {
    const auto &cli = *input.cli;
    if (cli.port.has_value()) {
      cfg.serverPort = {*cli.port, ConfigSource::Cli, "--port"};
      cfg.cliOverrideNames.push_back("--port");
    }
    if (cli.levelName.has_value()) {
      cfg.levelName = {*cli.levelName, ConfigSource::Cli, "--level-name"};
      cfg.cliOverrideNames.push_back("--level-name");
    }
    if (cli.assetsDir.has_value()) {
      cfg.assetsDir = {pathToUtf8(*cli.assetsDir), ConfigSource::Cli,
                       "--assets"};
      cfg.cliOverrideNames.push_back("--assets");
    }
    if (cli.safeMode) {
      cfg.safeMode = {true, ConfigSource::Cli, "--safeMode"};
      cfg.cliOverrideNames.push_back("--safeMode");
    }
    if (cli.acceptEula) {
      cfg.eulaAccepted = {true, ConfigSource::Cli, "--accept-eula"};
      cfg.cliOverrideNames.push_back("--accept-eula");
    }
    if (cli.readOnly) {
      cfg.readOnly = {true, ConfigSource::Cli, "--read-only"};
      cfg.cliOverrideNames.push_back("--read-only");
    }
  }

  // --- Recognized-but-unimplemented vanilla property warnings ---
  auto warnUnimplemented = [&](std::string_view key, std::string_view val) {
    cfg.warnings.push_back("WARN: property '" + std::string(key) + "=" +
                           std::string(val) +
                           "' is recognized but not implemented yet (TODO)");
  };

  if (cfg.enableRcon.value)
    warnUnimplemented("enable-rcon", "true");
  if (cfg.enableQuery.value)
    warnUnimplemented("enable-query", "true");
  if (cfg.enableJmxMonitoring.value)
    warnUnimplemented("enable-jmx-monitoring", "true");
  if (!cfg.enableStatus.value)
    warnUnimplemented("enable-status", "false");
  if (cfg.enforceSecureProfile.value)
    warnUnimplemented("enforce-secure-profile", "true");

  if (input.serverProperties.has_value()) {
    const auto &extra = input.serverProperties->extraProperties;
    auto checkBoolTrueExtra = [&](std::string_view k) {
      if (auto it = extra.find(std::string(k)); it != extra.end()) {
        if (auto b = parseBoolStrict(it->second); b && *b)
          warnUnimplemented(k, "true");
      }
    };
    auto checkIntNonZeroExtra = [&](std::string_view k) {
      if (auto it = extra.find(std::string(k)); it != extra.end()) {
        if (auto n = parseInt64Strict(it->second); n && *n != 0)
          warnUnimplemented(k, it->second);
      }
    };
    auto checkNonEmptyExtra = [&](std::string_view k) {
      if (auto it = extra.find(std::string(k));
          it != extra.end() && !trimAscii(it->second).empty()) {
        warnUnimplemented(k, it->second);
      }
    };

    checkBoolTrueExtra("management-server-enabled");
    checkBoolTrueExtra("prevent-proxy-connections");
    checkBoolTrueExtra("enable-code-of-conduct");
    checkBoolTrueExtra("hide-online-players");
    checkBoolTrueExtra("accepts-transfers");
    checkBoolTrueExtra("require-resource-pack");
    checkBoolTrueExtra("force-gamemode");
    checkIntNonZeroExtra("rate-limit");
    checkIntNonZeroExtra("player-idle-timeout");
    checkNonEmptyExtra("text-filtering-config");
    checkNonEmptyExtra("bug-report-link");
  }

  return res;
}

} // namespace tuff::server::config
