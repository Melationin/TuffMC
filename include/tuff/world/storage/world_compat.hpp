#pragma once
/// @file world_compat.hpp
/// @brief Read-only compatibility preflight gate (`WorldCompatReport`) for
///        TuffMC 26.1 world directories (`A_ReadWrite` / `B_ReadOnly` / `C_NeedsUpgrade` / `D_Refuse`).
///
/// Must remain strictly inside `tuff_core` with zero network header dependencies
/// and must NEVER modify disk bytes during assessment.

#include "tuff/core/asset_locator.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/storage/world_layout.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::storage {

inline constexpr std::int32_t kCurrentWorldDataVersion = 4786;
inline constexpr std::int32_t kMinSupportedDataVersion = 100;
inline constexpr std::int32_t kRegionFormatMcRegion = 19132;
inline constexpr std::int32_t kRegionFormatAnvil = 19133;

enum class CompatTier : std::uint8_t {
  A_ReadWrite = 0,
  B_ReadOnly = 1,
  C_NeedsUpgrade = 2,
  D_Refuse = 3,
};

enum class AccessIntent : std::uint8_t {
  ReadWrite = 0,
  ReadOnly = 1,
  CheckOnly = 2,
};

constexpr int compatTierExitCode(CompatTier tier) noexcept {
  switch (tier) {
  case CompatTier::A_ReadWrite:
    return 0;
  case CompatTier::B_ReadOnly:
    return 10;
  case CompatTier::C_NeedsUpgrade:
    return 20;
  case CompatTier::D_Refuse:
    return 30;
  }
  return 30;
}

std::string_view compatTierName(CompatTier tier) noexcept;
std::string_view accessIntentName(AccessIntent intent) noexcept;

struct DimensionCompatInfo {
  std::string id;
  std::string typeId;
  bool modeled = true;
  std::size_t regionFiles = 0;
  std::size_t sampledChunks = 0;
  std::optional<std::int32_t> chunkDvMin;
  std::optional<std::int32_t> chunkDvMax;
};

struct WorldCompatReport {
  CompatTier tier = CompatTier::A_ReadWrite;
  AccessIntent intent = AccessIntent::ReadWrite;
  LayoutKind layoutKind = LayoutKind::Empty;

  bool hasLevelDat = false;
  bool usedLevelDatOld = false;
  std::optional<std::int32_t> levelVersion;
  std::optional<std::int32_t> dataVersion;
  std::optional<std::int32_t> chunkDvMin;
  std::optional<std::int32_t> chunkDvMax;
  std::size_t sampledChunks = 0;
  std::size_t sampledEntityChunks = 0;
  std::size_t totalRegionFiles = 0;
  std::size_t corruptChunks = 0;

  bool lockConflict = false;
  bool assetsValid = true;
  bool diskSpaceSufficient = true;

  std::vector<DimensionCompatInfo> dimensions;
  std::vector<std::string> enabledDataPacks;
  std::vector<std::string> unknownDataPacks;
  std::vector<std::string> enabledFeatures;
  std::vector<std::string> unknownFeatures;
  std::vector<std::string> unmodeledDimensions;

  std::vector<std::string> reasons;
  std::vector<std::string> warnings;
  std::vector<std::string> evidencePaths;

  int exitCode() const noexcept { return compatTierExitCode(tier); }
  std::string formatText() const;
  std::string formatJson() const;
};

struct LevelDatReadResult {
  std::optional<nbt::RootTag> root;
  bool usedFallback = false;
  bool restoredPrimary = false;
  std::filesystem::path usedPath;
  std::string primaryError;
  std::string fallbackError;
};

/// Safely restores `level.dat` from `level.dat_old`, moving any existing
/// corrupt `level.dat` aside to `level.dat_corrupted_<timestamp>` first
/// (mirrors Java 26.1 `LevelStorageAccess.restoreLevelDataFromOld`).
/// Returns true if `level.dat` was restored.
bool restoreLevelDataFromOld(const WorldLayout &layout,
                             std::string *outError = nullptr);

/// Unified `level.dat` -> `level.dat_old` reader shared across compatibility
/// checks, metadata loading, and world upgrading (mirrors Java 26.1
/// `LevelStorageAccess.getUnfixedDataTagWithFallback`).
/// Strictly read-only when `restorePrimaryFromBackup` is false.
/// When `restorePrimaryFromBackup` is true and fallback succeeds, safely
/// restores `level.dat` from `level.dat_old`.
LevelDatReadResult readLevelDatWithFallback(const WorldLayout &layout,
                                            bool restorePrimaryFromBackup = false);

/// Pure read-only compatibility assessment of a world directory.
/// Never creates, writes, or modifies any files or directories.
WorldCompatReport assessWorld(const WorldLayout &layout,
                              const AssetLocatorResult *assets = nullptr,
                              AccessIntent intent = AccessIntent::ReadWrite,
                              bool fullScan = false,
                              bool lockHeldByOther = false);

} // namespace tuff::storage
