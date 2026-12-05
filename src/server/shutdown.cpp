#include "tuff/server/shutdown.hpp"

#include "tuff/server/logging.hpp"

#include <chrono>
#include <csignal>
#include <cstdio>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace tuff::server {

namespace {

volatile std::sig_atomic_t gStopRequested = 0;
volatile std::sig_atomic_t gForceAbortRequested = 0;

void recordSignalTrigger() noexcept {
  if (gStopRequested == 0) {
    gStopRequested = 1;
  } else {
    gForceAbortRequested = 1;
  }
}

void posixSignalHandler(int) noexcept { recordSignalTrigger(); }

#ifdef _WIN32
BOOL WINAPI win32CtrlHandler(DWORD ctrlType) noexcept {
  switch (ctrlType) {
  case CTRL_C_EVENT:
  case CTRL_BREAK_EVENT:
  case CTRL_CLOSE_EVENT:
  case CTRL_SHUTDOWN_EVENT:
    recordSignalTrigger();
    return TRUE;
  default:
    return FALSE;
  }
}
#endif

} // namespace

void installSignalHandlers() noexcept {
#ifdef _WIN32
  (void)SetConsoleCtrlHandler(win32CtrlHandler, TRUE);
#else
  struct sigaction sa {};
  sa.sa_handler = posixSignalHandler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  (void)::sigaction(SIGINT, &sa, nullptr);
  (void)::sigaction(SIGTERM, &sa, nullptr);
  (void)std::signal(SIGPIPE, SIG_IGN);
#endif
}

void uninstallSignalHandlers() noexcept {
#ifdef _WIN32
  (void)SetConsoleCtrlHandler(win32CtrlHandler, FALSE);
#else
  (void)std::signal(SIGINT, SIG_DFL);
  (void)std::signal(SIGTERM, SIG_DFL);
#endif
}

bool isStopRequested() noexcept { return gStopRequested != 0; }

bool isForceAbortRequested() noexcept { return gForceAbortRequested != 0; }

void requestStop() noexcept { gStopRequested = 1; }

void requestForceAbort() noexcept {
  gStopRequested = 1;
  gForceAbortRequested = 1;
}

void resetSignalStateForTest() noexcept {
  gStopRequested = 0;
  gForceAbortRequested = 0;
}

void handleSignalForTest(int sig) noexcept { posixSignalHandler(sig); }

std::string_view shutdownStageName(ShutdownStage stage) noexcept {
  switch (stage) {
  case ShutdownStage::RejectConnections:
    return "RejectConnections";
  case ShutdownStage::SavePlayers:
    return "SavePlayers";
  case ShutdownStage::DisconnectPlayers:
    return "DisconnectPlayers";
  case ShutdownStage::SaveWorldsDrainTickets:
    return "SaveWorlds:DrainTickets";
  case ShutdownStage::SaveWorldsFlushChunks:
    return "SaveWorlds:FlushChunks";
  case ShutdownStage::SaveWorldsSaveSavedData:
    return "SaveWorlds:SaveSavedData";
  case ShutdownStage::ReleaseLock:
    return "ReleaseLock";
  }
  return "Unknown";
}

bool ShutdownReport::allCompleted() const noexcept {
  return !forcedAbort && !timedOut;
}

std::vector<ShutdownStage> ShutdownReport::skippedErrorStages() const {
  std::vector<ShutdownStage> out;
  for (const auto &rec : stages) {
    if (rec.status == StageStatus::SkippedForceAbort ||
        rec.status == StageStatus::SkippedTimeout) {
      out.push_back(rec.stage);
    }
  }
  return out;
}

ShutdownReport ShutdownCoordinator::run(const ShutdownCallbacks &cb,
                                        ShutdownOptions opts) {
  ShutdownReport report;
  report.readOnly = opts.readOnly;
  report.stages.reserve(7);

  const auto totalStart = std::chrono::steady_clock::now();

  struct StageSpec {
    ShutdownStage stage;
    bool isWrite;
    const std::function<void()> *fn;
    const char *startBanner;
  };

  const StageSpec specs[] = {
      {ShutdownStage::RejectConnections, false, &cb.rejectConnections,
       "Stopping server"},
      {ShutdownStage::SavePlayers, true, &cb.savePlayers, "Saving players"},
      {ShutdownStage::DisconnectPlayers, false, &cb.disconnectPlayers, nullptr},
      {ShutdownStage::SaveWorldsDrainTickets, true, &cb.drainTickets,
       "Saving worlds"},
      {ShutdownStage::SaveWorldsFlushChunks, true, &cb.flushChunks, nullptr},
      {ShutdownStage::SaveWorldsSaveSavedData, true, &cb.saveSavedData,
       nullptr},
  };

  auto checkForceAbort = [&opts]() -> bool {
    if (opts.forceAbortCheck)
      return opts.forceAbortCheck();
    return isForceAbortRequested();
  };

  bool worldStageStarted = false;
  double worldElapsedMs = 0.0;

  for (const auto &spec : specs) {
    const std::string_view stageName = shutdownStageName(spec.stage);
    if (spec.isWrite && opts.readOnly) {
      report.stages.push_back(
          {spec.stage, stageName, StageStatus::SkippedReadOnly, 0.0});
      if (opts.logger) {
        opts.logger->info("Server thread",
                          "Skipping write stage '" + std::string(stageName) +
                              "' (read-only mode)");
      }
      continue;
    }

    // Check force-abort and timeout ONLY between stages so in-flight atomic
    // writes always complete cleanly.
    if (checkForceAbort()) {
      report.forcedAbort = true;
      report.stages.push_back(
          {spec.stage, stageName, StageStatus::SkippedForceAbort, 0.0});
      if (opts.logger) {
        opts.logger->error("Server thread",
                           "Force abort requested: skipped shutdown stage '" +
                               std::string(stageName) + "'");
      }
      continue;
    }

    if (opts.timeoutSeconds >= 0.0) {
      const double elapsedSec =
          std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                        totalStart)
              .count();
      if (elapsedSec >= opts.timeoutSeconds) {
        report.timedOut = true;
        report.stages.push_back(
            {spec.stage, stageName, StageStatus::SkippedTimeout, 0.0});
        if (opts.logger) {
          opts.logger->error("Server thread",
                             "Shutdown timeout exceeded: skipped stage '" +
                                 std::string(stageName) + "'");
        }
        continue;
      }
    }

    if (opts.logger && spec.startBanner != nullptr) {
      opts.logger->info("Server thread", spec.startBanner);
    }
    if (spec.stage == ShutdownStage::SaveWorldsDrainTickets)
      worldStageStarted = true;

    const auto stageStart = std::chrono::steady_clock::now();
    if (spec.fn && *spec.fn)
      (*spec.fn)();
    const double stageMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - stageStart)
            .count();

    if (spec.stage == ShutdownStage::SaveWorldsDrainTickets ||
        spec.stage == ShutdownStage::SaveWorldsFlushChunks ||
        spec.stage == ShutdownStage::SaveWorldsSaveSavedData) {
      worldElapsedMs += stageMs;
    }

    report.stages.push_back(
        {spec.stage, stageName, StageStatus::Completed, stageMs});
  }

  if (opts.logger && worldStageStarted && !report.forcedAbort &&
      !report.timedOut) {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "Saving worlds took %.2fs",
                  worldElapsedMs / 1000.0);
    opts.logger->info("Server thread", buf);
  }

  // ReleaseLock ALWAYS executes so session.lock / OS handles are released even
  // after force abort or timeout.
  {
    const auto lockStart = std::chrono::steady_clock::now();
    if (cb.releaseLock)
      cb.releaseLock();
    const double lockMs =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - lockStart)
            .count();
    report.stages.push_back({ShutdownStage::ReleaseLock,
                             shutdownStageName(ShutdownStage::ReleaseLock),
                             StageStatus::Completed, lockMs});
  }

  report.totalElapsedMs =
      std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - totalStart)
          .count();
  return report;
}

} // namespace tuff::server
