#include "tuff/network/server_properties.hpp"
#include "tuff/server/cli/dialect.hpp"
#include "tuff/server/config/effective_config.hpp"
#include "tuff/server/config/toml_lite.hpp"
#include "tuff/server/eula.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::net;
using namespace tuff::server;
using namespace tuff::server::cli;
using namespace tuff::server::config;

namespace {

void require(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << std::endl;
    std::exit(1);
  }
}

std::string readTextFile(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  require(static_cast<bool>(in), "failed to open file: " + path.string());
  std::ostringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

void writeTextFile(const std::filesystem::path &path, const std::string &text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  require(static_cast<bool>(out), "failed to write file: " + path.string());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  out.flush();
  require(static_cast<bool>(out), "failed to flush file: " + path.string());
}

void testCliDialectAndParser() {
  // 1. Zero args -> Dedicated
  {
    const char *argv[] = {"tuff_server"};
    const auto cls = classifyCliDialect(1, argv);
    require(cls.ok && cls.exitCode == 0, "zero-arg dialect ok");
    require(cls.dialect == CliDialect::Dedicated, "zero-arg is Dedicated");
    const auto parsed = parseDedicatedCli(1, argv);
    require(parsed.ok && parsed.exitCode == 0, "zero-arg dedicated parse ok");
    require(parsed.options.serverDir == ".", "default serverDir is '.'");
  }

  // 2. All existing smoke/CI CLI shapes MUST classify as Dev regardless of order
  const std::vector<std::vector<std::string>> devSmokeShapes = {
      // block_tags_server_smoke.py shape 1
      {"--port", "0", "--data-pack", "/tmp/pack", "--ticks", "20"},
      // block_tags_server_smoke.py shape 2
      {"--port", "0", "--world", "/tmp/world", "--ticks", "20"},
      // socket_test.py shape
      {"--port", "0", "--ticks", "160", "--command-permission-level", "4",
       "--debug-redstone-kit"},
      // backpressure_test.py shape
      {"--port", "0", "--ticks", "320", "--assets", "assets/protocol775",
       "--fluid-basin", "--debug-redstone-kit"},
      // managed_world_smoke.py shape
      {"--no-console", "--ticketed-world", "/tmp/tw", "--port", "0", "--ticks",
       "80", "--spawn", "-12.5,0.1,-12.5"},
      // Standalone triggers
      {"--world", "/tmp/readonly_world"},
      {"--schematic", "/tmp/build.litematic"},
      {"--ticketed-world", "/tmp/managed"},
      {"--fluid-basin"},
      {"--debug-redstone-kit"},
      {"--ticks", "5"},
      // Order independence
      {"--assets", "assets/protocol775", "--port", "0", "--ticks=10"},
  };
  for (std::size_t i = 0; i < devSmokeShapes.size(); ++i) {
    const auto cls = classifyCliDialectArgs(devSmokeShapes[i]);
    require(cls.ok && cls.exitCode == 0,
            "dev smoke shape #" + std::to_string(i) + " ok");
    require(cls.dialect == CliDialect::Dev,
            "dev smoke shape #" + std::to_string(i) + " classified as Dev");
  }

  // 3. Dedicated-only shapes -> Dedicated
  {
    const auto cls = classifyCliDialectArgs(
        {"--server-dir", "/srv/mc", "--level-name", "survival_world",
         "--port", "25570", "--nogui", "--accept-eula", "--safeMode"});
    require(cls.ok && cls.dialect == CliDialect::Dedicated,
            "dedicated flags classify as Dedicated");
  }

  // 4. Mixing Dedicated-only flags with Dev triggers -> exit code 2
  const std::vector<std::vector<std::string>> mixedShapes = {
      {"--ticks", "20", "--init-settings"},
      {"--initSettings", "--ticks", "20"},
      {"--accept-eula", "--world", "/tmp/w"},
      {"--check-world", "/tmp/w", "--fluid-basin"},
      {"--nogui", "--debug-redstone-kit"},
      {"-nogui", "--ticks", "10"},
      {"--server-dir", "/srv", "--schematic", "x.litematic"},
      {"--universe", "/srv", "--ticks", "1"},
      {"--level-name", "world", "--ticketed-world", "/tmp/w"},
      {"--config", "tuff.toml", "--ticks", "5"},
      {"--safeMode", "--ticks", "5"},
      {"--read-only", "--ticks", "5"},
      {"--forceUpgrade", "--ticks", "5"},
  };
  for (std::size_t i = 0; i < mixedShapes.size(); ++i) {
    const auto cls = classifyCliDialectArgs(mixedShapes[i]);
    require(!cls.ok && cls.exitCode == 2,
            "mixed shape #" + std::to_string(i) + " returns exitCode=2");
    require(!cls.error.empty(), "mixed shape returns explicit error");
  }

  // 5. Full DedicatedCliOptions parsing + aliases + TODO flags
  {
    const auto p = parseDedicatedCliArgs(
        {"--universe", "/srv/mc", "--level-name", "hardcore_smp", "--port",
         "25580", "-nogui", "--accept-eula", "--config", "/srv/mc/custom.toml",
         "--assets", "/opt/tuff/assets", "--safeMode", "--read-only"});
    require(p.ok && p.exitCode == 0, "full dedicated parse ok");
    require(p.options.serverDir == "/srv/mc", "--universe sets serverDir");
    require(p.options.explicitServerDir, "explicitServerDir set");
    require(p.options.levelName == "hardcore_smp", "--level-name parsed");
    require(p.options.port == 25580, "--port parsed");
    require(p.options.nogui, "-nogui alias parsed");
    require(p.options.acceptEula, "--accept-eula parsed");
    require(p.options.configPath == std::filesystem::path("/srv/mc/custom.toml"),
            "--config parsed");
    require(p.options.assetsDir == std::filesystem::path("/opt/tuff/assets"),
            "--assets parsed");
    require(p.options.safeMode, "--safeMode parsed");
    require(p.options.readOnly, "--read-only parsed");
  }
  {
    const auto p = parseDedicatedCliArgs(
        {"--check-world", "/srv/world", "--full", "--json"});
    require(p.ok && p.options.checkWorld == std::filesystem::path("/srv/world"),
            "--check-world parsed");
    require(p.options.checkWorldFull && p.options.checkWorldJson,
            "--full and --json parsed");
  }
  {
    const auto p = parseDedicatedCliArgs({"--full"});
    require(!p.ok && p.exitCode == 2, "--full without --check-world rejected");
  }
  {
    const auto p = parseDedicatedCliArgs({"--read-only", "--forceUpgrade"});
    require(!p.ok && p.exitCode == 2,
            "--read-only + --forceUpgrade rejected");
  }
  {
    const auto p1 = parseDedicatedCliArgs({"--eraseCache"});
    require(p1.ok && p1.exitCode == 0 && p1.options.eraseCache,
            "--eraseCache is accepted in dedicated CLI");
    const auto p1b =
        parseDedicatedCliArgs({"--forceUpgrade", "--eraseCache"});
    require(p1b.ok && p1b.exitCode == 0 && p1b.options.forceUpgrade &&
                p1b.options.eraseCache,
            "--forceUpgrade --eraseCache accepted together");
    const auto p1c = parseDedicatedCliArgs({"--eraseCache=1"});
    require(!p1c.ok && p1c.exitCode == 2,
            "--eraseCache with inline value rejected");
    const auto p2 = parseDedicatedCliArgs({"--recreateRegionFiles"});
    require(!p2.ok && p2.exitCode == 2 &&
                p2.error.find("TODO") != std::string::npos,
            "--recreateRegionFiles returns explicit TODO error");
  }
  {
    const auto h = parseDedicatedCliArgs({"-h"});
    require(h.ok && h.exitCode == 0 && h.options.showHelp, "-h sets showHelp");
    const auto v = parseDedicatedCliArgs({"--version"});
    require(v.ok && v.exitCode == 0 && v.options.showVersion,
            "--version sets showVersion");
    const auto mods = parseDedicatedCliArgs({"--list-mods"});
    require(mods.ok && mods.options.listMods && !mods.options.listModsJson,
            "plain Mod listing");
    const auto json = parseDedicatedCliArgs({"--json", "--list-mods"});
    require(json.ok && json.options.listMods && json.options.listModsJson &&
                !json.options.checkWorldJson, "Mod JSON is independent of world checks");
    for (const auto &bad : std::vector<std::vector<std::string>>{
             {"--list-mods=1"}, {"--list-mods", "--version"},
             {"--list-mods", "--check-world", "."}, {"--list-mods", "--ticks", "1"},
             {"--list-mods", "--full"}, {"--json"}}) {
      const auto result = parseDedicatedCliArgs(bad);
      require(!result.ok && result.exitCode == 2, "reject invalid Mod query flags");
    }
    const std::string help = dedicatedHelpText();
    require(help.find("--list-mods") != std::string::npos, "help lists Mod query");
    require(help.find("--server-dir") != std::string::npos &&
                help.find("--init-settings") != std::string::npos &&
                help.find("--check-world") != std::string::npos &&
                help.find("--accept-eula") != std::string::npos &&
                help.find("TUFF_") != std::string::npos,
            "dedicatedHelpText contains required sections");
    const std::string ver = versionText("jemalloc");
    require(ver.find("26.1") != std::string::npos &&
                ver.find("775") != std::string::npos &&
                ver.find("4786") != std::string::npos,
            "versionText contains version, protocol, DataVersion");
  }
}

void testTomlLiteAndValidation(const std::filesystem::path &dir) {
  // 1. Default template parses cleanly with zero warnings
  const std::string tmpl = defaultTuffTomlTemplate();
  const auto tmplRes = parseTuffToml(tmpl, "tuff.toml");
  require(tmplRes.ok, "default tuff.toml template parses cleanly: " + tmplRes.error);
  require(tmplRes.warnings.empty(), "default tuff.toml has zero warnings");
  require(tmplRes.config.immediateMobRemoval &&
              !*tmplRes.config.immediateMobRemoval->asBool(),
          "immediate mob removal is opt-in");
  require(!parseTuffToml("[simulation]\nimmediate_mob_removal = 1\n").ok,
          "immediate mob removal requires a boolean");
  require(tmplRes.config.storagePreserveBlockStateNbt &&
              !*tmplRes.config.storagePreserveBlockStateNbt->asBool(),
          "block state extension preservation is opt-in");
  require(tmplRes.config.configVersion && *tmplRes.config.configVersion->asInt() == 1,
          "default config_version == 1");
  require(tmplRes.config.threadsWorldgen && *tmplRes.config.threadsWorldgen->asInt() == 0,
          "default threads.worldgen == 0");
  require(tmplRes.config.shutdownTimeoutS && *tmplRes.config.shutdownTimeoutS->asInt() == 60,
          "default shutdown.timeout_s == 60");
  require(tmplRes.config.compatPropertiesWriteMode &&
              *tmplRes.config.compatPropertiesWriteMode->asString() == "preserve",
          "default properties_write_mode == preserve");

  // 2. Line numbers and origin tracking
  const std::string customToml =
      "# line 1\n"
      "config_version = 1\n"
      "[threads]\n"
      "worldgen = 4\n"
      "light = 2 # inline comment\n"
      "[shutdown]\n"
      "timeout_s = 90\n";
  const auto customRes = parseTuffToml(customToml, "tuff.toml");
  require(customRes.ok, "custom toml ok");
  require(customRes.config.threadsWorldgen->line == 4, "worldgen on line 4");
  require(customRes.config.threadsWorldgen->origin == "tuff.toml:4",
          "worldgen origin is tuff.toml:4");
  require(customRes.config.threadsLight->line == 5 &&
              *customRes.config.threadsLight->asInt() == 2,
          "light with inline comment parsed");
  require(customRes.config.shutdownTimeoutS->origin == "tuff.toml:7" &&
              *customRes.config.shutdownTimeoutS->asInt() == 90,
          "shutdown.timeout_s parsed");

  for (int n : {-1, 0, 1, 6, 64, 65}) {
    const auto parsed = parseTuffToml(
        "config_version = 1\n[threads]\nnetwork = " + std::to_string(n) + "\n",
        "tuff.toml");
    require(parsed.ok == (n >= 0 && n <= 64), "network thread range");
    if (parsed.ok)
      require(parsed.config.threadsNetwork &&
                  *parsed.config.threadsNetwork->asInt() == n,
              "network worker count preserved");
  }

  // 3. Reject vanilla server.properties keys anywhere in tuff.toml
  const std::string vanillaLeak1 =
      "config_version = 1\n"
      "server-port = 25565\n";
  const auto leakRes1 = parseTuffToml(vanillaLeak1, "tuff.toml");
  require(!leakRes1.ok && leakRes1.error.find("server-port") != std::string::npos,
          "top-level vanilla key rejected in tuff.toml");

  const std::string vanillaLeak2 =
      "config_version = 1\n"
      "[compat]\n"
      "online-mode = false\n";
  const auto leakRes2 = parseTuffToml(vanillaLeak2, "tuff.toml");
  require(!leakRes2.ok && leakRes2.error.find("online-mode") != std::string::npos,
          "section vanilla key rejected in tuff.toml");

  // 4. Reject unknown section with error (and suggestion)
  const auto badSecRes = parseTuffToml("[threadz]\nworldgen = 2\n", "tuff.toml");
  require(!badSecRes.ok &&
              badSecRes.error.find("[threadz]") != std::string::npos &&
              badSecRes.error.find("[threads]") != std::string::npos,
          "unknown section rejected with suggestion");

  // 5. Unknown key inside valid section -> warning with Levenshtein suggestion
  const auto typoKeyRes = parseTuffToml(
      "config_version = 1\n"
      "[threads]\n"
      "worldgne = 6\n"
      "[memory]\n"
      "alocator = \"system\"\n",
      "tuff.toml");
  require(typoKeyRes.ok, "unknown key in valid section does not fail");
  require(typoKeyRes.warnings.size() == 2, "two warnings emitted");
  require(typoKeyRes.warnings[0].find("worldgen") != std::string::npos,
          "Levenshtein suggests 'worldgen' for 'worldgne'");
  require(typoKeyRes.warnings[1].find("allocator") != std::string::npos,
          "Levenshtein suggests 'allocator' for 'alocator'");

  // 6. loadOrCreateTuffToml creates default file if missing
  const auto tomlPath = dir / "toml_create" / "tuff.toml";
  const auto diskRes = loadOrCreateTuffToml(tomlPath);
  require(diskRes.ok && std::filesystem::exists(tomlPath),
          "loadOrCreateTuffToml created file");
}

void testEffectiveConfigPrecedence() {
  // Prepare layer 4: server.properties
  const std::string propText =
      "# custom props\n"
      "server-port=25566\n"
      "level-name=props_world\n"
      "online-mode=false\n"
      "motd=FromProperties\n"
      "enable-rcon=true\n"
      "enable-query=true\n"
      "enable-jmx-monitoring=true\n"
      "enable-status=false\n"
      "enforce-secure-profile=true\n"
      "rate-limit=50\n";
  const ServerProperties props = ServerProperties::parse(propText);

  // Prepare layer 3: tuff.toml
  const std::string tomlText =
      "config_version = 1\n"
      "[paths]\n"
      "assets = \"/toml/assets\"\n"
      "[threads]\n"
      "worldgen = 3\n"
      "light = 2\n"
      "[compat]\n"
      "safe_mode = false\n"
      "[storage]\n"
      "preserve_block_state_nbt = true\n"
      "[simulation]\n"
      "immediate_mob_removal = true\n";
  const auto tomlRes = parseTuffToml(tomlText, "tuff.toml");
  require(tomlRes.ok, "toml parse ok for precedence test");

  // Prepare layer 2: TUFF_* env
  std::map<std::string, std::string> env = {
      {"TUFF_SERVER_PORT", "25570"},
      {"TUFF_LEVEL_NAME", "env_world"},
      {"TUFF_MOTD", "FromEnv"},
      {"TUFF_THREADS_WORLDGEN", "6"},
      {"TUFF_THREADS_NETWORK", "4"},
      {"TUFF_ASSETS_DIR", "/env/assets"},
      {"TUFF_EULA", "true"},
  };

  // Prepare layer 1: CLI
  const auto cliParsed = parseDedicatedCliArgs(
      {"--port", "25590", "--assets", "/cli/assets", "--safeMode"});
  require(cliParsed.ok, "cli parse ok");

  EffectiveConfigInput input;
  input.dialect = CliDialect::Dedicated;
  input.cli = cliParsed.options;
  input.toml = tomlRes.config;
  input.serverProperties = props;
  input.envOverrides = env;

  const EffectiveConfigResult effRes = resolveEffectiveConfig(input);
  require(effRes.ok, "resolveEffectiveConfig ok: " + effRes.error);
  const EffectiveConfig &cfg = effRes.config;

  // CLI > Env > Properties > Builtin
  require(cfg.serverPort.value == 25590 &&
              cfg.serverPort.source == ConfigSource::Cli &&
              cfg.serverPort.origin == "--port",
          "server-port resolved from CLI");
  require(cfg.assetsDir.value == "/cli/assets" &&
              cfg.assetsDir.source == ConfigSource::Cli &&
              cfg.assetsDir.origin == "--assets",
          "assets resolved from CLI");
  require(cfg.safeMode.value == true &&
              cfg.safeMode.source == ConfigSource::Cli &&
              cfg.safeMode.origin == "--safeMode",
          "safeMode resolved from CLI over toml=false");

  // Env > Properties / Toml
  require(cfg.levelName.value == "env_world" &&
              cfg.levelName.source == ConfigSource::Env &&
              cfg.levelName.origin == "TUFF_LEVEL_NAME",
          "level-name resolved from TUFF_LEVEL_NAME");
  require(cfg.motd.value == "FromEnv" && cfg.motd.source == ConfigSource::Env &&
              cfg.motd.origin == "TUFF_MOTD",
          "motd resolved from TUFF_MOTD");
  require(cfg.threadsNetwork.value == 4 &&
              cfg.threadsNetwork.source == ConfigSource::Env,
          "network pool size from TUFF_THREADS_NETWORK");
  require(cfg.threadsWorldgen.value == 6 &&
              cfg.threadsWorldgen.source == ConfigSource::Env &&
              cfg.threadsWorldgen.origin == "TUFF_THREADS_WORLDGEN",
          "threads.worldgen resolved from TUFF_THREADS_WORLDGEN");
  require(cfg.eulaAccepted.value == true &&
              cfg.eulaAccepted.source == ConfigSource::Env &&
              cfg.eulaAccepted.origin == "TUFF_EULA",
          "eula resolved from TUFF_EULA");

  require(cfg.preserveBlockStateNbt.value &&
              cfg.preserveBlockStateNbt.source == ConfigSource::TuffToml,
          "storage.preserve_block_state_nbt is read from TOML");
  require(cfg.immediateMobRemoval.value &&
              cfg.immediateMobRemoval.source == ConfigSource::TuffToml,
          "immediate mob removal enabled by TOML");
  env["TUFF_SIMULATION_IMMEDIATE_MOB_REMOVAL"] = "false";
  env["TUFF_STORAGE_PRESERVE_BLOCK_STATE_NBT"] = "false";
  input.envOverrides = env;
  const auto overridden = resolveEffectiveConfig(input);
  require(overridden.ok && !overridden.config.immediateMobRemoval.value &&
              overridden.config.immediateMobRemoval.source == ConfigSource::Env,
          "environment overrides immediate mob removal");
  require(overridden.ok && !overridden.config.preserveBlockStateNbt.value &&
              overridden.config.preserveBlockStateNbt.source == ConfigSource::Env,
          "environment overrides block state preservation");

  // Toml > Builtin
  require(cfg.threadsLight.value == 2 &&
              cfg.threadsLight.source == ConfigSource::TuffToml &&
              cfg.threadsLight.origin == "tuff.toml:6",
          "threads.light resolved from tuff.toml:6");

  // Properties > Builtin
  require(cfg.onlineMode.value == false &&
              cfg.onlineMode.source == ConfigSource::ServerProperties &&
              cfg.onlineMode.origin == "server.properties:4",
          "online-mode resolved from server.properties:4");

  // Builtin defaults (not set in any layer)
  require(cfg.maxPlayers.value == 20 &&
              cfg.maxPlayers.source == ConfigSource::BuiltinDefault &&
              cfg.maxPlayers.origin == "builtin:26.1",
          "max-players falls back to builtin:26.1");
  require(cfg.serverIp.value.empty() &&
              cfg.serverIp.source == ConfigSource::BuiltinDefault,
          "Dedicated server-ip defaults to empty");
  require(cfg.gamemode.value == 0 && cfg.enableCommandBlock.value == false,
          "Dedicated defaults match 26.1 (survival, command blocks off)");

  // Recognized-but-unimplemented vanilla property warnings
  auto hasWarningFor = [&](std::string_view substr) {
    for (const std::string &w : cfg.warnings) {
      if (w.find(substr) != std::string::npos &&
          w.find("TODO") != std::string::npos) {
        return true;
      }
    }
    return false;
  };
  require(hasWarningFor("enable-rcon=true"), "WARN for enable-rcon=true");
  require(hasWarningFor("enable-query=true"), "WARN for enable-query=true");
  require(hasWarningFor("enable-jmx-monitoring=true"),
          "WARN for enable-jmx-monitoring=true");
  require(hasWarningFor("enable-status=false"), "WARN for enable-status=false");
  require(hasWarningFor("enforce-secure-profile=true"),
          "WARN for enforce-secure-profile=true");
  require(hasWarningFor("rate-limit=50"), "WARN for rate-limit=50");

  // Report formatting
  const std::string single = cfg.formatConfigReport("level-name");
  require(single.find("level-name = env_world") != std::string::npos &&
              single.find("env TUFF_LEVEL_NAME") != std::string::npos,
          "formatConfigReport single key");
  const std::string summary = cfg.formatStartupSummary();
  require(summary.find("server.properties (10 keys") != std::string::npos &&
              summary.find("tuff.toml") != std::string::npos &&
              summary.find("env override") != std::string::npos,
          "formatStartupSummary includes counts and sources");
}

void testSeedHashingAndRandomSeed() {
  // Hand-derived Java WorldOptions.parseSeed + String.hashCode() test vectors:
  // 1) Empty / whitespace -> nullopt
  require(!ServerProperties::parseLevelSeed("").has_value(), "empty seed -> nullopt");
  require(!ServerProperties::parseLevelSeed("   \t ").has_value(), "whitespace seed -> nullopt");

  // 2) Exact signed 64-bit Long.parseLong cases
  require(ServerProperties::parseLevelSeed("-0") == 0LL, "\"-0\" -> 0");
  require(ServerProperties::parseLevelSeed("0") == 0LL, "\"0\" -> 0");
  require(ServerProperties::parseLevelSeed("+42") == 42LL, "\"+42\" -> 42");
  require(ServerProperties::parseLevelSeed(" -9223372036854775808 ") ==
              std::numeric_limits<std::int64_t>::min(),
          "INT64_MIN exact");
  require(ServerProperties::parseLevelSeed("9223372036854775807") ==
              std::numeric_limits<std::int64_t>::max(),
          "INT64_MAX exact");

  // 3) "abc":
  //    'a'=97, 'b'=98, 'c'=99
  //    h = 31*(31*97 + 98) + 99 = 31*3105 + 99 = 96354
  require(ServerProperties::parseLevelSeed("abc") == 96354LL, "\"abc\" -> 96354");

  // 4) "雪" (U+96EA):
  //    UTF-16 code unit: [0x96EA] = 38634
  //    h = 38634
  require(ServerProperties::parseLevelSeed("\xE9\x9B\xAA") == 38634LL,
          "\"雪\" -> 38634");

  // 5) "雪世界" (U+96EA, U+4E16, U+754C):
  //    38634, 19990, 30028
  //    h = 31*(31*38634 + 19990) + 30028 = 31*1217644 + 30028 = 37776992
  require(ServerProperties::parseLevelSeed("\xE9\x9B\xAA\xE4\xB8\x96\xE7\x95\x8C") ==
              37776992LL,
          "\"雪世界\" -> 37776992");

  // 6) "😀" (U+1F600):
  //    v = 0x1F600 - 0x10000 = 0x0F600
  //    high surrogate = 0xD800 + (0x0F600 >> 10) = 0xD83D (55357)
  //    low  surrogate = 0xDC00 + (0x0F600 & 0x3FF) = 0xDE00 (56832)
  //    h = 31 * 55357 + 56832 = 1716067 + 56832 = 1772899
  require(ServerProperties::parseLevelSeed("\xF0\x9F\x98\x80") == 1772899LL,
          "\"😀\" surrogate pair -> 1772899");

  // 7) "9223372036854775808" (Long.MAX_VALUE + 1):
  //    Long.parseLong overflows -> falls through to String.hashCode()
  //    UTF-16 units: '9','2','2','3','3','7','2','0','3','6','8','5','4','7','7','5','8','0','8'
  //    int32 wrapping accumulation = -1773151197, sign-extended to int64_t
  require(ServerProperties::parseLevelSeed("9223372036854775808") == -1773151197LL,
          "\"9223372036854775808\" overflow falls through to Java hashCode -1773151197");

  // 8) generateRandomSeed produces distinct 64-bit seeds
  std::set<std::int64_t> seeds;
  for (int i = 0; i < 8; ++i)
    seeds.insert(ServerProperties::generateRandomSeed());
  require(seeds.size() >= 6, "generateRandomSeed produces non-constant seeds");
}

void testPropertiesPreserveAndIso88591(const std::filesystem::path &dir) {
  const std::string rawWithComments =
      "# User top comment\n"
      "! Exclamation comment\n"
      "\n"
      "server-port : 25565\n"
      "motd=Old\\u0020Motd\n"
      "custom-unknown=keep_value\n";

  ServerProperties props = ServerProperties::parse(rawWithComments);
  props.motd = "Updated Motd";

  // Preserve mode: retains comments, blank line, formatting of unchanged keys,
  // updates modified key, and appends missing defaults.
  const std::string preserved = props.serialize(PropertiesWriteMode::Preserve);
  require(preserved.find("# User top comment\n") != std::string::npos,
          "Preserve keeps # comment");
  require(preserved.find("! Exclamation comment\n") != std::string::npos,
          "Preserve keeps ! comment");
  require(preserved.find("server-port : 25565\n") != std::string::npos,
          "Preserve keeps unchanged key verbatim");
  require(preserved.find("motd=Updated Motd\n") != std::string::npos,
          "Preserve updates modified key");
  require(preserved.find("custom-unknown=keep_value\n") != std::string::npos,
          "Preserve keeps unknown key");
  require(preserved.find("view-distance=10\n") != std::string::npos,
          "Preserve appends missing default key");

  // Vanilla mode: Properties.store style (timestamp header, sorted, strips comments)
  const std::string vanilla = props.serialize(PropertiesWriteMode::Vanilla);
  require(vanilla.find("#Minecraft server properties\n") == 0,
          "Vanilla writes header");
  require(vanilla.find("# User top comment") == std::string::npos,
          "Vanilla strips user comments");
  require(vanilla.find("custom-unknown=keep_value") != std::string::npos,
          "Vanilla still retains unknown key");

  // ISO-8859-1 fallback when file contains invalid UTF-8 (0xE9 = 'é' in Latin-1)
  const auto latinPath = dir / "latin1.properties";
  writeTextFile(latinPath, std::string("motd=Caf\xE9 Server\nserver-port=25569\n"));
  const ServerProperties latinProps = ServerProperties::load(latinPath);
  require(latinProps.motd == "Caf\xC3\xA9 Server",
          "ISO-8859-1 byte 0xE9 decoded to UTF-8 'é'");
  require(latinProps.serverPort == 25569, "ISO-8859-1 file parsed port");
}

void testEulaFlow(const std::filesystem::path &dir) {
  // 1. Missing eula.txt -> creates eula.txt(false), server.properties, tuff.toml; exitCode=1
  const auto d1 = dir / "eula_missing";
  {
    EulaCheckOptions opts;
    opts.serverDir = d1;
    opts.envTuffEula = std::nullopt;
    const EulaOutcome res = runEulaAndInitFlow(opts);
    require(res.status == EulaOutcome::Status::NotAgreedExitOne &&
                res.exitCode == 1 && !res.eulaAgreed,
            "missing eula.txt returns exitCode=1");
    require(res.generatedEulaFile && res.generatedPropertiesFile &&
                res.generatedTomlFile,
            "missing eula.txt generates all 3 template files");
    require(std::filesystem::exists(d1 / "eula.txt") &&
                std::filesystem::exists(d1 / "server.properties") &&
                std::filesystem::exists(d1 / "tuff.toml"),
            "all 3 files exist on disk");
    require(!readEulaAgreed(d1 / "eula.txt"), "generated eula.txt is false");
    require(res.promptLines.size() == 2 &&
                res.promptLines[0].find("https://aka.ms/MinecraftEULA") !=
                    std::string::npos &&
                res.promptLines[1].find("You need to agree to the EULA") !=
                    std::string::npos,
            "exact 2-line bilingual EULA prompt returned");

    // 2. Existing eula=false -> still exitCode=1
    const EulaOutcome res2 = runEulaAndInitFlow(opts);
    require(res2.status == EulaOutcome::Status::NotAgreedExitOne &&
                res2.exitCode == 1 && !res2.generatedEulaFile,
            "existing eula=false returns exitCode=1 without regenerating");
  }

  // 3. --accept-eula -> writes eula=true with method + timestamp comment
  {
    EulaCheckOptions opts;
    opts.serverDir = d1;
    opts.acceptEulaCli = true;
    const EulaOutcome res = runEulaAndInitFlow(opts);
    require(res.status == EulaOutcome::Status::Accepted && res.exitCode == 0 &&
                res.eulaAgreed,
            "--accept-eula succeeds");
    const std::string eulaContent = readTextFile(d1 / "eula.txt");
    require(eulaContent.find("--accept-eula") != std::string::npos &&
                eulaContent.find("eula=true") != std::string::npos,
            "eula.txt records --accept-eula and eula=true");
  }

  // 4. TUFF_EULA=TRUE (env) -> writes eula=true with TUFF_EULA=TRUE + timestamp
  const auto d2 = dir / "eula_env";
  {
    EulaCheckOptions opts;
    opts.serverDir = d2;
    opts.envTuffEula = true;
    const EulaOutcome res = runEulaAndInitFlow(opts);
    require(res.status == EulaOutcome::Status::Accepted && res.exitCode == 0 &&
                res.eulaAgreed,
            "TUFF_EULA=TRUE succeeds");
    const std::string eulaContent = readTextFile(d2 / "eula.txt");
    require(eulaContent.find("TUFF_EULA=TRUE") != std::string::npos &&
                eulaContent.find("eula=true") != std::string::npos,
            "eula.txt records TUFF_EULA=TRUE");
  }

  // 5. Case-insensitive eula=TRUE already in file -> Accepted
  const auto d3 = dir / "eula_case";
  writeTextFile(d3 / "eula.txt", "eula=TrUe\n");
  {
    EulaCheckOptions opts;
    opts.serverDir = d3;
    opts.envTuffEula = std::nullopt;
    const EulaOutcome res = runEulaAndInitFlow(opts);
    require(res.status == EulaOutcome::Status::Accepted && res.exitCode == 0 &&
                res.eulaAgreed,
            "case-insensitive eula=TrUe accepted");
  }

  // 6. --init-settings -> generates/completes all 3 files and exits 0 even with eula=false
  const auto d4 = dir / "init_settings";
  writeTextFile(d4 / "server.properties",
                "# keep this comment\nserver-port=25599\n");
  {
    EulaCheckOptions opts;
    opts.serverDir = d4;
    opts.initSettings = true;
    opts.envTuffEula = std::nullopt;
    const EulaOutcome res = runEulaAndInitFlow(opts);
    require(res.status == EulaOutcome::Status::InitializedExitZero &&
                res.exitCode == 0,
            "--init-settings exits 0 without EULA agreement");
    require(std::filesystem::exists(d4 / "eula.txt") &&
                std::filesystem::exists(d4 / "tuff.toml") &&
                std::filesystem::exists(d4 / "server.properties"),
            "--init-settings ensures all 3 files");
    const std::string propsContent = readTextFile(d4 / "server.properties");
    require(propsContent.find("# keep this comment") != std::string::npos &&
                propsContent.find("server-port=25599") != std::string::npos &&
                propsContent.find("online-mode=true") != std::string::npos,
            "--init-settings preserves comments and completes missing defaults");
  }
}

void testWatchdogMaxTickTimeResolution() {
  // 1. Default -> 60000 ms (matches Vanilla 26.1 DedicatedServerProperties)
  {
    EffectiveConfigInput in;
    in.envOverrides = std::map<std::string, std::string>{};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok, "default effective config ok");
    require(res.config.effectiveWatchdogMaxTickTimeMs() == 60000,
            "S5B-P0-15: default effectiveWatchdogMaxTickTimeMs == 60000");
  }

  // 2. server.properties max-tick-time=15000 -> 15000 ms
  {
    EffectiveConfigInput in;
    in.serverProperties = ServerProperties::parse("max-tick-time=15000\n");
    in.envOverrides = std::map<std::string, std::string>{};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok && res.config.effectiveWatchdogMaxTickTimeMs() == 15000,
            "S5B-P0-15: server.properties max-tick-time=15000");
  }

  // 3. server.properties max-tick-time=-1 (or 0) -> disabled (0)
  {
    EffectiveConfigInput in;
    in.serverProperties = ServerProperties::parse("max-tick-time=-1\n");
    in.envOverrides = std::map<std::string, std::string>{};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok && res.config.effectiveWatchdogMaxTickTimeMs() == 0,
            "S5B-P0-15: max-tick-time=-1 disables watchdog");
  }

  // 4. tuff.toml watchdog.max_tick_time_ms overrides server.properties
  {
    const auto tomlRes =
        parseTuffToml("config_version = 1\n[watchdog]\nmax_tick_time_ms = 25000\n",
                      "tuff.toml");
    require(tomlRes.ok, "toml parse ok");
    EffectiveConfigInput in;
    in.serverProperties = ServerProperties::parse("max-tick-time=60000\n");
    in.toml = tomlRes.config;
    in.envOverrides = std::map<std::string, std::string>{};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok && res.config.effectiveWatchdogMaxTickTimeMs() == 25000,
            "S5B-P0-15: tuff.toml watchdog.max_tick_time_ms=25000 overrides");
  }

  // 5. tuff.toml watchdog.max_tick_time_ms = -1 disables watchdog even when max-tick-time > 0
  {
    const auto tomlRes =
        parseTuffToml("config_version = 1\n[watchdog]\nmax_tick_time_ms = -1\n",
                      "tuff.toml");
    require(tomlRes.ok, "toml parse ok");
    EffectiveConfigInput in;
    in.serverProperties = ServerProperties::parse("max-tick-time=60000\n");
    in.toml = tomlRes.config;
    in.envOverrides = std::map<std::string, std::string>{};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok && res.config.effectiveWatchdogMaxTickTimeMs() == 0,
            "S5B-P0-15: tuff.toml watchdog.max_tick_time_ms=-1 disables watchdog");
  }

  // 6. Env TUFF_MAX_TICK_TIME propagates to effectiveWatchdogMaxTickTimeMs and toServerProperties
  {
    EffectiveConfigInput in;
    in.envOverrides =
        std::map<std::string, std::string>{{"TUFF_MAX_TICK_TIME", "12000"}};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok && res.config.effectiveWatchdogMaxTickTimeMs() == 12000,
            "S5B-P0-15: TUFF_MAX_TICK_TIME=12000");
    const auto sp = res.config.toServerProperties();
    require(sp.extraProperties.at("max-tick-time") == "12000",
            "S5B-P0-15: toServerProperties preserves overridden max-tick-time");
  }
}

void testBatch3DedicatedServerProperties() {
  // 1. Defaults match Vanilla 26.1 DedicatedServerProperties.java
  {
    const ServerProperties def;
    require(def.pauseWhenEmptySeconds == 60,
            "S5B-P0-14: default pause-when-empty-seconds == 60");
    require(!def.hardcore, "S5B-P1-10: default hardcore == false");
    require(def.broadcastConsoleToOps,
            "S5B-P1-13: default broadcast-console-to-ops == true");
    require(def.maxWorldSize == 29999984,
            "S5B-P1-14: default max-world-size == 29999984");
    require(!def.acceptsTransfers,
            "S5A-P1-1: default accepts-transfers == false");
    require(def.initialEnabledPacks == "vanilla" &&
                def.parsedInitialEnabledPacks() ==
                    std::vector<std::string>{"vanilla"},
            "S5B-P1-6: default initial-enabled-packs == vanilla");
    require(def.initialDisabledPacks.empty() &&
                def.parsedInitialDisabledPacks().empty(),
            "S5B-P1-6: default initial-disabled-packs is empty");
  }

  // 2. Parsing, clamping, CSV pack splitting, and serialize/parse round-trip
  {
    const std::string raw =
        "pause-when-empty-seconds=15\n"
        "hardcore=true\n"
        "allow-flight=true\n"
        "broadcast-console-to-ops=false\n"
        "max-world-size=2048\n"
        "accepts-transfers=true\n"
        "initial-enabled-packs= vanilla , file/one , , file/two \n"
        "initial-disabled-packs= file/bad , file/skip \n";
    const ServerProperties parsed = ServerProperties::parse(raw);
    require(parsed.pauseWhenEmptySeconds == 15,
            "S5B-P0-14: parsed pause-when-empty-seconds");
    require(parsed.hardcore, "S5B-P1-10: parsed hardcore=true");
    require(parsed.allowFlight, "S5B-P1-12: parsed allow-flight=true");
    require(!parsed.broadcastConsoleToOps,
            "S5B-P1-13: parsed broadcast-console-to-ops=false");
    require(parsed.maxWorldSize == 2048,
            "S5B-P1-14: parsed max-world-size=2048");
    require(parsed.acceptsTransfers,
            "S5A-P1-1: parsed accepts-transfers=true");
    require(parsed.parsedInitialEnabledPacks() ==
                std::vector<std::string>({"vanilla", "file/one", "file/two"}),
            "S5B-P1-6: parsed initial-enabled-packs CSV");
    require(parsed.parsedInitialDisabledPacks() ==
                std::vector<std::string>({"file/bad", "file/skip"}),
            "S5B-P1-6: parsed initial-disabled-packs CSV");

    const ServerProperties rt =
        ServerProperties::parse(parsed.serialize(PropertiesWriteMode::Vanilla));
    require(rt.pauseWhenEmptySeconds == 15 && rt.hardcore && rt.allowFlight &&
                !rt.broadcastConsoleToOps && rt.maxWorldSize == 2048 &&
                rt.acceptsTransfers &&
                rt.parsedInitialEnabledPacks() ==
                    parsed.parsedInitialEnabledPacks() &&
                rt.parsedInitialDisabledPacks() ==
                    parsed.parsedInitialDisabledPacks(),
            "Batch3 DedicatedServerProperties round-trip preserved");

    EffectiveConfigInput in;
    in.serverProperties = parsed;
    in.envOverrides = std::map<std::string, std::string>{};
    const auto res = resolveEffectiveConfig(in);
    require(res.ok, "resolveEffectiveConfig ok with batch3 properties");
    const ServerProperties merged = res.config.toServerProperties(parsed);
    require(merged.pauseWhenEmptySeconds == 15 && merged.hardcore &&
                !merged.broadcastConsoleToOps && merged.maxWorldSize == 2048 &&
                merged.acceptsTransfers,
            "EffectiveConfig::toServerProperties preserves batch3 fields");
  }

  // 3. Boundary clamping: max-world-size in [1, 29999984], pause-when-empty-seconds <= 0 disables
  {
    const ServerProperties low = ServerProperties::parse(
        "max-world-size=-10\npause-when-empty-seconds=0\n");
    require(low.maxWorldSize == 1, "S5B-P1-14: max-world-size clamps low to 1");
    require(low.pauseWhenEmptySeconds == 0,
            "S5B-P0-14: pause-when-empty-seconds=0 preserved");

    const ServerProperties high = ServerProperties::parse(
        "max-world-size=99999999\npause-when-empty-seconds=-5\n");
    require(high.maxWorldSize == 29999984,
            "S5B-P1-14: max-world-size clamps high to 29999984");
    require(high.pauseWhenEmptySeconds == -5,
            "S5B-P0-14: negative pause-when-empty-seconds preserved");
  }
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path scratch =
      argc > 1 ? std::filesystem::path(argv[1])
               : (std::filesystem::temp_directory_path() /
                  "tuff_server_config_cli_eula_test");
  std::error_code ec;
  std::filesystem::remove_all(scratch, ec);
  std::filesystem::create_directories(scratch, ec);

  testCliDialectAndParser();
  testTomlLiteAndValidation(scratch);
  testEffectiveConfigPrecedence();
  testSeedHashingAndRandomSeed();
  testPropertiesPreserveAndIso88591(scratch);
  testEulaFlow(scratch);
  testWatchdogMaxTickTimeResolution();
  testBatch3DedicatedServerProperties();

  std::cout << "server_config_cli_eula_test: ALL PASSED" << std::endl;
  return 0;
}
