#pragma once
/// @file dialect.hpp
/// @brief CLI 方言判定（Dedicated vs Dev）与专用服务端参数解析（对齐 §5.1 / §5.3）。

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::server::cli {

enum class CliDialect : std::uint8_t {
  Dedicated,
  Dev,
};

struct DialectClassification {
  CliDialect dialect = CliDialect::Dedicated;
  bool ok = true;
  int exitCode = 0; // 0 = ok, 2 = mixed-dialect CLI error
  std::string error;
  std::string matchedDevFlag;
  std::string matchedDedicatedFlag;
};

struct DedicatedCliOptions {
  std::filesystem::path serverDir = ".";
  bool explicitServerDir = false;
  std::optional<std::string> levelName;
  std::optional<int> port;
  bool nogui = false;
  bool initSettings = false;
  bool acceptEula = false;
  std::optional<std::filesystem::path> configPath;
  std::optional<std::filesystem::path> assetsDir;
  bool safeMode = false;
  bool readOnly = false;
  std::optional<std::filesystem::path> checkWorld;
  bool checkWorldFull = false;
  bool checkWorldJson = false;
  bool forceUpgrade = false;
  bool eraseCache = false;
  bool recreateRegionFiles = false;
  bool showHelp = false;
  bool showVersion = false;
  bool listMods = false;
  bool listModsJson = false;
};

struct DedicatedParseResult {
  bool ok = true;
  int exitCode = 0; // 0 = ok, 2 = CLI error
  std::string error;
  DedicatedCliOptions options;
};

/// 扫描完整 argv（跳过 argv[0]）后判定 CLI 方言；混用 Dedicated 与 Dev 专属参数返回 exitCode=2。
DialectClassification classifyCliDialect(int argc, const char *const *argv);

/// 扫描参数列表（不含 argv[0]）判定 CLI 方言。
DialectClassification classifyCliDialectArgs(const std::vector<std::string> &args);

/// 解析 Dedicated 方言命令行参数。
DedicatedParseResult parseDedicatedCli(int argc, const char *const *argv);

/// 解析 Dedicated 方言参数列表（不含 argv[0]）。
DedicatedParseResult parseDedicatedCliArgs(const std::vector<std::string> &args);

/// 返回 §5.3 中英双语 `--help` 文本。
std::string dedicatedHelpText();

/// 返回 `--version` 版本与构建信息文本。
std::string versionText(std::string_view allocatorName = "jemalloc");

} // namespace tuff::server::cli
