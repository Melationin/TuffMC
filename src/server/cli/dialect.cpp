#include "tuff/server/cli/dialect.hpp"

#include <limits>
#include <sstream>

namespace tuff::server::cli {
namespace {

std::string_view extractFlagName(std::string_view arg) noexcept {
  const std::size_t eq = arg.find('=');
  return eq == std::string_view::npos ? arg : arg.substr(0, eq);
}

bool isDevTriggerFlag(std::string_view flag) noexcept {
  return flag == "--ticks" || flag == "--schematic" || flag == "--world" ||
         flag == "--ticketed-world" || flag == "--fluid-basin" ||
         flag == "--debug-redstone-kit";
}

bool isDedicatedOnlyFlag(std::string_view flag) noexcept {
  return flag == "--list-mods" || flag == "--init-settings" || flag == "--initSettings" ||
         flag == "--accept-eula" || flag == "--check-world" ||
         flag == "--forceUpgrade" || flag == "--safeMode" ||
         flag == "--read-only" || flag == "--server-dir" ||
         flag == "--universe" || flag == "--level-name" ||
         flag == "--config" || flag == "--nogui" || flag == "-nogui" ||
         flag == "--eraseCache" || flag == "--recreateRegionFiles";
}

std::optional<int> parseStrictIntInRange(std::string_view sv, int minVal,
                                         int maxVal) noexcept {
  if (sv.empty())
    return std::nullopt;
  std::size_t i = 0;
  bool negative = false;
  if (sv[i] == '-') {
    negative = true;
    ++i;
  } else if (sv[i] == '+') {
    ++i;
  }
  if (i >= sv.size())
    return std::nullopt;
  long long acc = 0;
  const long long limit =
      static_cast<long long>(std::numeric_limits<int>::max()) + 1LL;
  for (; i < sv.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(sv[i]);
    if (c < '0' || c > '9')
      return std::nullopt;
    acc = acc * 10LL + static_cast<long long>(c - '0');
    if (acc > limit)
      return std::nullopt;
  }
  const long long val = negative ? -acc : acc;
  if (val < minVal || val > maxVal)
    return std::nullopt;
  return static_cast<int>(val);
}

std::filesystem::path pathFromUtf8(std::string_view sv) {
  std::u8string u8(sv.begin(), sv.end());
  return std::filesystem::path(u8);
}

} // namespace

DialectClassification classifyCliDialect(int argc, const char *const *argv) {
  std::vector<std::string> args;
  if (argc > 1 && argv != nullptr) {
    args.reserve(static_cast<std::size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
      if (argv[i] != nullptr)
        args.emplace_back(argv[i]);
    }
  }
  return classifyCliDialectArgs(args);
}

DialectClassification classifyCliDialectArgs(const std::vector<std::string> &args) {
  DialectClassification result;
  for (const std::string &raw : args) {
    const std::string_view flag = extractFlagName(raw);
    if (result.matchedDevFlag.empty() && isDevTriggerFlag(flag)) {
      result.matchedDevFlag = std::string(flag);
    }
    if (result.matchedDedicatedFlag.empty() && isDedicatedOnlyFlag(flag)) {
      result.matchedDedicatedFlag = std::string(flag);
    }
  }

  if (!result.matchedDevFlag.empty() && !result.matchedDedicatedFlag.empty()) {
    result.ok = false;
    result.exitCode = 2;
    result.dialect = CliDialect::Dev;
    result.error = "error: '" + result.matchedDedicatedFlag +
                   "' is a dedicated-server option and cannot be combined with "
                   "dev option '" +
                   result.matchedDevFlag + "'";
    return result;
  }

  result.dialect =
      result.matchedDevFlag.empty() ? CliDialect::Dedicated : CliDialect::Dev;
  return result;
}

DedicatedParseResult parseDedicatedCli(int argc, const char *const *argv) {
  std::vector<std::string> args;
  if (argc > 1 && argv != nullptr) {
    args.reserve(static_cast<std::size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
      if (argv[i] != nullptr)
        args.emplace_back(argv[i]);
    }
  }
  return parseDedicatedCliArgs(args);
}

DedicatedParseResult parseDedicatedCliArgs(const std::vector<std::string> &args) {
  DedicatedParseResult res;

  const DialectClassification dialect = classifyCliDialectArgs(args);
  if (!dialect.ok) {
    res.ok = false;
    res.exitCode = dialect.exitCode;
    res.error = dialect.error;
    return res;
  }
  if (dialect.dialect != CliDialect::Dedicated) {
    res.ok = false;
    res.exitCode = 2;
    res.error = "error: dev option '" + dialect.matchedDevFlag +
                "' cannot be parsed as dedicated-server CLI";
    return res;
  }

  auto fail = [&res](std::string msg) -> DedicatedParseResult {
    res.ok = false;
    res.exitCode = 2;
    res.error = std::move(msg);
    return res;
  };

  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string &raw = args[i];
    const std::size_t eq = raw.find('=');
    const std::string_view flag =
        eq == std::string::npos ? std::string_view(raw)
                                : std::string_view(raw).substr(0, eq);
    const bool hasInlineVal = (eq != std::string::npos);

    auto takeValue = [&](std::string &outVal) -> bool {
      if (hasInlineVal) {
        outVal = raw.substr(eq + 1);
        return !outVal.empty();
      }
      if (i + 1 >= args.size())
        return false;
      outVal = args[++i];
      return true;
    };

    if (flag == "--help" || flag == "-h") {
      if (hasInlineVal)
        return fail("error: option '" + std::string(flag) +
                    "' does not take a value");
      res.options.showHelp = true;
      continue;
    }
    if (flag == "--list-mods") {
      if (hasInlineVal || res.options.listMods)
        return fail("error: expected --list-mods [--json]");
      res.options.listMods = true;
      continue;
    }
    if (flag == "--version") {
      if (hasInlineVal)
        return fail("error: option '--version' does not take a value");
      res.options.showVersion = true;
      continue;
    }
    if (flag == "--nogui" || flag == "-nogui") {
      if (hasInlineVal)
        return fail("error: option '" + std::string(flag) +
                    "' does not take a value");
      res.options.nogui = true;
      continue;
    }
    if (flag == "--init-settings" || flag == "--initSettings") {
      if (hasInlineVal)
        return fail("error: option '" + std::string(flag) +
                    "' does not take a value");
      res.options.initSettings = true;
      continue;
    }
    if (flag == "--accept-eula") {
      if (hasInlineVal)
        return fail("error: option '--accept-eula' does not take a value");
      res.options.acceptEula = true;
      continue;
    }
    if (flag == "--safeMode") {
      if (hasInlineVal)
        return fail("error: option '--safeMode' does not take a value");
      res.options.safeMode = true;
      continue;
    }
    if (flag == "--read-only") {
      if (hasInlineVal)
        return fail("error: option '--read-only' does not take a value");
      res.options.readOnly = true;
      continue;
    }
    if (flag == "--full") {
      if (hasInlineVal)
        return fail("error: option '--full' does not take a value");
      res.options.checkWorldFull = true;
      continue;
    }
    if (flag == "--json") {
      if (hasInlineVal)
        return fail("error: option '--json' does not take a value");
      res.options.checkWorldJson = true;
      continue;
    }
    if (flag == "--forceUpgrade") {
      if (hasInlineVal)
        return fail("error: option '--forceUpgrade' does not take a value");
      res.options.forceUpgrade = true;
      continue;
    }
    if (flag == "--eraseCache") {
      if (hasInlineVal)
        return fail("error: option '--eraseCache' does not take a value");
      res.options.eraseCache = true;
      continue;
    }
    if (flag == "--recreateRegionFiles") {
      // TODO: implement full region file rewrite during world maintenance.
      res.options.recreateRegionFiles = true;
      continue;
    }
    if (flag == "--server-dir" || flag == "--universe") {
      std::string val;
      if (!takeValue(val))
        return fail("error: option '" + std::string(flag) +
                    "' requires a directory argument");
      res.options.serverDir = pathFromUtf8(val);
      res.options.explicitServerDir = true;
      continue;
    }
    if (flag == "--level-name") {
      std::string val;
      if (!takeValue(val) || val.empty())
        return fail("error: option '--level-name' requires a non-empty name");
      res.options.levelName = std::move(val);
      continue;
    }
    if (flag == "--port") {
      std::string val;
      if (!takeValue(val))
        return fail("error: option '--port' requires an integer (0..65535)");
      const auto parsed = parseStrictIntInRange(val, 0, 65535);
      if (!parsed)
        return fail("error: invalid port '" + val +
                    "' (expected integer in 0..65535)");
      res.options.port = *parsed;
      continue;
    }
    if (flag == "--config") {
      std::string val;
      if (!takeValue(val))
        return fail("error: option '--config' requires a file path");
      res.options.configPath = pathFromUtf8(val);
      continue;
    }
    if (flag == "--assets") {
      std::string val;
      if (!takeValue(val))
        return fail("error: option '--assets' requires a directory path");
      res.options.assetsDir = pathFromUtf8(val);
      continue;
    }
    if (flag == "--check-world") {
      std::string val;
      if (!takeValue(val))
        return fail("error: option '--check-world' requires a world directory");
      res.options.checkWorld = pathFromUtf8(val);
      continue;
    }

    if (!raw.empty() && raw[0] == '-') {
      return fail("error: unknown dedicated-server option '" + raw +
                  "'. Run with --help for usage.");
    }
    return fail("error: unexpected positional argument '" + raw +
                "'. Run with --help for usage.");
  }

  if (res.options.listMods) {
    if (args.size() != (res.options.checkWorldJson ? 2u : 1u))
      return fail("error: --list-mods accepts only --json");
    res.options.listModsJson = res.options.checkWorldJson;
    res.options.checkWorldJson = false;
    return res;
  }
  if (res.options.showHelp || res.options.showVersion) {
    return res;
  }

  if (res.options.recreateRegionFiles) {
    return fail(
        "error: '--recreateRegionFiles' is not implemented yet (TODO: full "
        "region file rewrite).");
  }
  if ((res.options.checkWorldFull || res.options.checkWorldJson) &&
      !res.options.checkWorld.has_value()) {
    return fail(
        "error: '--full' requires --check-world. '--json' requires "
        "--check-world or --list-mods.");
  }
  if (res.options.readOnly && res.options.forceUpgrade) {
    return fail(
        "error: '--read-only' cannot be combined with '--forceUpgrade'.");
  }

  return res;
}

std::string dedicatedHelpText() {
  return "TuffMC 26.1 dedicated server (protocol 775, DataVersion 4786)\n"
         "用法 / Usage: tuff_server [options]\n"
         "  零参数时在当前目录按原版服务端约定启动（读取 server.properties / eula.txt / level-name）。\n"
         "\n"
         "常用启动 / Common:\n"
         "  --server-dir <dir>        服务端根目录（默认 .；别名 --universe）\n"
         "  --level-name <name>       覆盖 server.properties 的 level-name\n"
         "  --port <n>                覆盖 server-port（不写回 server.properties）\n"
         "  --nogui                   兼容原版参数（TuffMC 始终无 GUI）\n"
         "\n"
         "配置与安全 / Configuration & safety:\n"
         "  --init-settings           生成/补齐 eula.txt、server.properties、tuff.toml 后退出\n"
         "  --accept-eula             同意 Minecraft EULA（等价 TUFF_EULA=TRUE），用于容器/CI\n"
         "  --config <file>           指定 tuff.toml（默认 <server-dir>/tuff.toml）\n"
         "  --assets <dir>            资产目录（发现链见 README；亦可用 TUFF_ASSETS_DIR）\n"
         "  --safeMode                仅加载 vanilla 数据包\n"
         "  --read-only               只读打开世界，不写回任何数据\n"
         "\n"
         "世界维护 / World maintenance:\n"
         "  --check-world <dir>       无损预检：输出兼容档位 A/B/C/D 与原因（--full 全量，--json 机读）\n"
         "  --forceUpgrade            旧版本存档：先备份到 ../backups，再原子迁移到 26.1 布局\n"
         "  --eraseCache              配合 --forceUpgrade 清除区块高度图与光照缓存\n"
         "  --recreateRegionFiles     重写全部 region 文件（TODO：未实现时显式报错）\n"
         "\n"
         "信息 / Info:\n"
         "  --help, -h                显示本帮助\n"
         "  --version                 显示版本、资产版本与构建信息\n"
         "  --list-mods [--json]      列出编入此服务端的 Mod 后退出\n"
         "\n"
         "开发者与测试 / Developer & test (Dev 方言，任一出现即切换):\n"
         "  --ticks N  --world <dir>（只读导入，非原版 level-name 语义）  --schematic <file>\n"
         "  --ticketed-world <dir>  --fluid-basin  --debug-redstone-kit  --no-console  --spawn\n"
         "  详见 docs/server_dev_cli.md\n"
         "\n"
         "环境变量：TUFF_<原版键大写>（如 TUFF_ONLINE_MODE）、TUFF_<SECTION>_<KEY>（如 TUFF_THREADS_WORLDGEN）、TUFF_EULA、TUFF_ASSETS_DIR\n"
         "优先级：CLI > TUFF_* > tuff.toml > server.properties > 26.1 默认值；运行中可用 /tuff config 查看每项来源。\n";
}

std::string versionText(std::string_view allocatorName) {
  std::ostringstream out;
  out << "TuffMC 0.1.0 (Minecraft 26.1, protocol 775, DataVersion 4786, C++20";
  if (!allocatorName.empty()) {
    out << ", allocator=" << allocatorName;
  }
  out << ")\n";
  return out.str();
}

} // namespace tuff::server::cli
