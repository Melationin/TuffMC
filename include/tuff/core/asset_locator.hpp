#pragma once
/// @file asset_locator.hpp
/// @brief 7-step asset directory discovery and validation for TuffMC 26.1 assets.
///
/// Discovery precedence:
///   1. CLI `--assets <dir>`
///   2. `TUFF_ASSETS_DIR` environment variable
///   3. `tuff.toml` `[paths].assets`
///   4. `<exe_dir>/assets`
///   5. `<exe_dir>/../share/tuffmc/assets`
///   6. `<cwd>/assets`
///   7. Compiled-in `TUFF_ASSETS_DIR_DEFAULT`
///
/// Must remain strictly inside `tuff_core` with zero network header dependencies.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

enum class AssetSource : std::uint8_t {
  Cli = 0,
  Env = 1,
  Toml = 2,
  ExeDir = 3,
  InstallShare = 4,
  Cwd = 5,
  CompiledIn = 6,
};

std::string_view assetSourceName(AssetSource source) noexcept;

struct AssetSearchAttempt {
  AssetSource source = AssetSource::Cli;
  std::filesystem::path candidatePath;
  bool configured = false;
  bool valid = false;
  std::string reason;
};

struct AssetLocateOptions {
  std::optional<std::filesystem::path> cliAssetsDir;
  std::optional<std::filesystem::path> envAssetsDir;
  std::optional<std::filesystem::path> tomlAssetsDir;
  std::optional<std::filesystem::path> executableDir;
  std::optional<std::filesystem::path> cwd;
  std::optional<std::filesystem::path> compiledInDefault;

  /// Test helpers to isolate from process env / CMake compiled-in fallback.
  bool disableProcessEnv = false;
  bool disableCompiledInDefault = false;

  std::vector<std::string> requiredCategories = {
      "protocol775",
      "worldgen26_1",
      "loot26_1",
  };
};

struct AssetLocatorResult {
  bool ok = false;
  AssetSource source = AssetSource::Cli;
  std::filesystem::path rootPath;
  bool hasManifest = false;
  std::string version = "26.1";
  std::int32_t dataVersion = 4786;
  std::vector<std::string> presentCategories;
  std::vector<std::string> missingCategories;
  std::vector<AssetSearchAttempt> attempts;
  std::string errorMessage;

  std::filesystem::path categoryPath(std::string_view category) const {
    return rootPath.empty() ? std::filesystem::path{} : (rootPath / category);
  }
  std::string formatSummary() const;
  std::string formatError() const;
};

class AssetLocator {
public:
  static AssetLocatorResult locate(const AssetLocateOptions &options = {});
  static AssetLocatorResult validateRoot(
      const std::filesystem::path &root, AssetSource source = AssetSource::Cli,
      const std::vector<std::string> &requiredCategories = {
          "protocol775", "worldgen26_1", "loot26_1"});
  static std::filesystem::path currentExecutableDir();
  static std::filesystem::path compiledInDefaultPath();
};

} // namespace tuff
