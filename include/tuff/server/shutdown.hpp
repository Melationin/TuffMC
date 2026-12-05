#pragma once
/// @file shutdown.hpp
/// @brief Async-signal-safe shutdown signal handlers (`SIGINT`/`SIGTERM` / Windows
/// `SetConsoleCtrlHandler`) and ordered graceful shutdown state machine.

#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace tuff::server {

class ServerLogger;

/// Install process-wide async-signal-safe handlers:
/// 1st signal sets `isStopRequested()`; 2nd signal sets `isForceAbortRequested()`.
void installSignalHandlers() noexcept;

/// Restore default signal / console ctrl handlers.
void uninstallSignalHandlers() noexcept;

bool isStopRequested() noexcept;
bool isForceAbortRequested() noexcept;

/// Programmatic stop trigger (e.g. `/stop` command or TTY Ctrl+C).
void requestStop() noexcept;
void requestForceAbort() noexcept;

/// Test helpers to reset global signal flags or simulate signal delivery.
void resetSignalStateForTest() noexcept;
void handleSignalForTest(int sig) noexcept;

enum class ShutdownStage : std::uint8_t {
  RejectConnections = 0,
  SavePlayers = 1,
  DisconnectPlayers = 2,
  SaveWorldsDrainTickets = 3,
  SaveWorldsFlushChunks = 4,
  SaveWorldsSaveSavedData = 5,
  ReleaseLock = 6,
};

std::string_view shutdownStageName(ShutdownStage stage) noexcept;

enum class StageStatus : std::uint8_t {
  Completed = 0,
  SkippedReadOnly = 1,
  SkippedForceAbort = 2,
  SkippedTimeout = 3,
};

struct ShutdownCallbacks {
  std::function<void()> rejectConnections;
  std::function<void()> savePlayers;
  std::function<void()> disconnectPlayers;
  std::function<void()> drainTickets;
  std::function<void()> flushChunks;
  std::function<void()> saveSavedData;
  std::function<void()> releaseLock;
};

struct ShutdownOptions {
  bool readOnly = false;
  double timeoutSeconds = 60.0;
  ServerLogger *logger = nullptr;
  /// Optional override for force-abort checks between stages (defaults to `isForceAbortRequested()`).
  std::function<bool()> forceAbortCheck;
};

struct StageRecord {
  ShutdownStage stage;
  std::string_view name;
  StageStatus status = StageStatus::Completed;
  double elapsedMs = 0.0;
};

struct ShutdownReport {
  std::vector<StageRecord> stages;
  bool readOnly = false;
  bool forcedAbort = false;
  bool timedOut = false;
  double totalElapsedMs = 0.0;

  bool allCompleted() const noexcept;
  std::vector<ShutdownStage> skippedErrorStages() const;
};

class ShutdownCoordinator {
public:
  /// Execute shutdown stages in vanilla 26.1 order:
  /// `RejectConnections -> SavePlayers -> DisconnectPlayers ->
  ///  SaveWorlds(DrainTickets + FlushChunks + SaveSavedData) -> ReleaseLock`.
  ///
  /// - Write stages (`SavePlayers`, `DrainTickets`, `FlushChunks`, `SaveSavedData`)
  ///   are skipped cleanly when `opts.readOnly == true`.
  /// - `timeoutSeconds` and `forceAbortRequested` are checked ONLY between stages
  ///   (never aborting mid-atomic-write); any skipped stages are logged as `ERROR`.
  /// - `ReleaseLock` always executes at the end to release `session.lock`.
  static ShutdownReport run(const ShutdownCallbacks &cb,
                            ShutdownOptions opts = {});
};

} // namespace tuff::server
