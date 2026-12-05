#pragma once
/// @file world_upgrader.hpp
/// @brief Safe `--forceUpgrade` world upgrader (verified ZIP backup, rollback-safe
///        atomic directory & SavedData migration, chunk DataFixer pass, and final
///        `level.dat` commit) plus 26.1 SavedData codec helpers.
///
/// Must remain strictly inside `tuff_core` with zero network header dependencies.

#include "tuff/core/nbt.hpp"
#include "tuff/world/storage/world_compat.hpp"
#include "tuff/world/storage/world_layout.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace tuff {
class BossBarManager;
class World;
struct WeatherState;
namespace command {
struct StopwatchStore;
} // namespace command
} // namespace tuff

namespace tuff::storage {

enum class UpgradeFaultPoint : std::uint8_t {
  None = 0,
  AfterBackup = 1,
  DuringDirMigration = 2,
  DuringChunkUpgrade = 3,
  BeforeWriteLevelDat = 4,
};

struct UpgradeProgress {
  std::string phase;
  std::string dimensionId;
  std::size_t totalChunks = 0;
  std::size_t upgradedChunks = 0;
  std::size_t skippedChunks = 0;
  std::string currentItem;
};

struct WorldUpgradeOptions {
  std::filesystem::path worldRoot;
  std::filesystem::path backupsDir;
  bool createBackup = true;
  bool verifyBackup = true;
  bool eraseCache = false;
  bool recreateRegionFiles = false;
  std::function<void(const UpgradeProgress &)> progressCallback;

  /// Test-only deterministic fault injection hook to verify rollback safety.
  UpgradeFaultPoint testFaultPoint = UpgradeFaultPoint::None;
};

struct WorldUpgradeResult {
  bool ok = false;
  bool rolledBack = false;
  std::filesystem::path backupArchivePath;
  std::size_t backupFileCount = 0;
  std::size_t migratedDirectories = 0;
  std::size_t migratedPlayerFiles = 0;
  std::size_t extractedSavedDataFiles = 0;
  std::size_t upgradedChunks = 0;
  std::size_t skippedChunks = 0;
  std::string errorMessage;
};

class WorldUpgrader {
public:
  static WorldUpgradeResult run(const WorldUpgradeOptions &options);
};

// ---------------------------------------------------------------------------
// 26.1 SavedData & world_gen_settings.dat bidirectional helpers
// ---------------------------------------------------------------------------

/// Builds or normalizes a 26.1 `world_gen_settings.dat` root NBT document:
/// - writes `DataVersion = 4786`
/// - writes `generate_structures` (migrating from `generate_features` if present)
/// - ensures `minecraft:overworld`, `minecraft:the_nether`, `minecraft:the_end`
///   generators have complete 26.1 `biome_source` + `settings`
/// - preserves all unknown root/data/dimension/generator fields.
void normalizeWorldGenSettingsDocument(nbt::RootTag &document,
                                       std::int64_t fallbackSeed = 0);

/// Loads `data/minecraft/weather.dat` (DataVersion 4786) into `out`.
/// Returns false if file does not exist; throws `nbt::Error` on invalid format/future DV.
bool loadWeatherSavedData(const WorldLayout &layout, WeatherState &out,
                          nbt::RootTag *outRawDocument = nullptr);

/// Atomically writes `data/minecraft/weather.dat` (preserving unknown fields in
/// `existingDocument` if provided or already on disk). Returns true if written.
bool saveWeatherSavedData(const WorldLayout &layout, const WeatherState &state,
                          const nbt::RootTag *existingDocument = nullptr);

/// Loads `data/minecraft/custom_boss_events.dat` into `manager`.
/// Returns false if file does not exist.
bool loadCustomBossEventsSavedData(const WorldLayout &layout,
                                   BossBarManager &manager,
                                   nbt::RootTag *outRawDocument = nullptr);

/// Atomically writes `data/minecraft/custom_boss_events.dat` (preserving unknown
/// top-level fields if already present).
bool saveCustomBossEventsSavedData(const WorldLayout &layout,
                                   const BossBarManager &manager,
                                   const nbt::RootTag *existingDocument = nullptr);

/// Loads `data/minecraft/stopwatches.dat` into `store`.
/// Returns false if file does not exist.
bool loadStopwatchesSavedData(const WorldLayout &layout,
                              command::StopwatchStore &store,
                              nbt::RootTag *outRawDocument = nullptr);

/// Atomically writes `data/minecraft/stopwatches.dat` (preserving unknown
/// top-level fields if already present).
bool saveStopwatchesSavedData(const WorldLayout &layout,
                              const command::StopwatchStore &store,
                              const nbt::RootTag *existingDocument = nullptr);

/// Per-World StopwatchStore registry (mirrors `BossBarManager::forWorld`).
command::StopwatchStore &stopwatchesForWorld(const World &world);
void clearStopwatchesForWorld(const World &world);

} // namespace tuff::storage
