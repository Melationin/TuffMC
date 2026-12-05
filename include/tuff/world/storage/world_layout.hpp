#pragma once
/// @file world_layout.hpp
/// @brief Single source of truth for Minecraft Java 26.1 world directory paths
///        and read-only layout detection (`Modern26_1` / `LegacyPre4772` / `Mixed` / `Empty`).
///
/// Mirrors `net.minecraft.world.level.storage.LevelResource` and
/// `net.minecraft.world.level.dimension.DimensionType.getStorageFolder`.
/// Must remain strictly inside `tuff_core` with zero network header dependencies.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::storage {

enum class LayoutKind : std::uint8_t {
  Modern26_1 = 0,
  LegacyPre4772 = 1,
  Mixed = 2,
  Empty = 3,
};

std::string_view layoutKindName(LayoutKind kind) noexcept;

/// Canonical 26.1 world directory layout accessor and read-only detector.
class WorldLayout {
public:
  WorldLayout() = default;
  explicit WorldLayout(std::filesystem::path worldRoot,
                       LayoutKind kind = LayoutKind::Modern26_1);

  /// Read-only probe of `worldRoot`. Never creates files or directories.
  static WorldLayout detect(const std::filesystem::path &worldRoot);

  const std::filesystem::path &worldRoot() const noexcept { return worldRoot_; }
  const std::filesystem::path &root() const noexcept { return worldRoot_; }
  LayoutKind kind() const noexcept { return kind_; }

  std::optional<std::int32_t> detectedDataVersion() const noexcept {
    return detectedDataVersion_;
  }
  bool usedLevelDatOld() const noexcept { return usedLevelDatOld_; }
  const std::vector<std::filesystem::path> &legacyArtifacts() const noexcept {
    return legacyArtifacts_;
  }

  // Root metadata & lock
  std::filesystem::path levelDat() const;
  std::filesystem::path levelDatOld() const;
  std::filesystem::path sessionLock() const;

  // 26.1 player storage (`players/{data,stats,advancements}`)
  std::filesystem::path playerDataDir() const;
  std::filesystem::path playerData(std::string_view dashedUuid) const;
  std::filesystem::path playerDataOld(std::string_view dashedUuid) const;
  std::filesystem::path playerStatsDir() const;
  std::filesystem::path playerStats(std::string_view dashedUuid) const;
  std::filesystem::path playerAdvancementsDir() const;
  std::filesystem::path playerAdvancements(std::string_view dashedUuid) const;

  // Global SavedData (`data/<ns>/<id>.dat`)
  std::filesystem::path globalSavedData(std::string_view ns,
                                        std::string_view id) const;

  // Dimension storage (`dimensions/<ns>/<path>/...`)
  std::filesystem::path dimensionRoot(std::string_view dimId) const;
  std::filesystem::path regionDir(std::string_view dimId) const;
  std::filesystem::path entitiesDir(std::string_view dimId) const;
  std::filesystem::path poiDir(std::string_view dimId) const;
  std::filesystem::path dimensionSavedData(std::string_view dimId,
                                           std::string_view id) const;
  std::filesystem::path dimensionSavedData(std::string_view dimId,
                                           std::string_view ns,
                                           std::string_view id) const;

  // World packs & generated structures
  std::filesystem::path datapacksDir() const;
  std::filesystem::path generatedDir() const;

private:
  std::filesystem::path worldRoot_;
  LayoutKind kind_ = LayoutKind::Empty;
  std::optional<std::int32_t> detectedDataVersion_;
  bool usedLevelDatOld_ = false;
  std::vector<std::filesystem::path> legacyArtifacts_;
};

} // namespace tuff::storage
