#include "tuff/server/console_input.hpp"
#include "tuff/server/logging.hpp"
#include "tuff/server/session_lock.hpp"
#include "tuff/server/shutdown.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <zlib.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

using namespace tuff::server;

std::string readWholeFile(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary);
  assert(in.good());
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string gunzipFile(const std::filesystem::path &p) {
  const std::string compressed = readWholeFile(p);
  assert(compressed.size() >= 2);
  assert(static_cast<unsigned char>(compressed[0]) == 0x1f &&
         static_cast<unsigned char>(compressed[1]) == 0x8b);

  z_stream zs{};
  assert(inflateInit2(&zs, MAX_WBITS + 16) == Z_OK);
  struct Guard {
    z_stream *s;
    ~Guard() { inflateEnd(s); }
  } guard{&zs};

  zs.next_in =
      reinterpret_cast<Bytef *>(const_cast<char *>(compressed.data()));
  zs.avail_in = static_cast<uInt>(compressed.size());

  std::string out;
  char buf[4096];
  for (;;) {
    zs.next_out = reinterpret_cast<Bytef *>(buf);
    zs.avail_out = sizeof(buf);
    const int rc = inflate(&zs, Z_NO_FLUSH);
    const std::size_t have = sizeof(buf) - zs.avail_out;
    out.append(buf, have);
    if (rc == Z_STREAM_END)
      break;
    assert(rc == Z_OK);
  }
  return out;
}

std::chrono::system_clock::time_point makeLocalTime(int year, int month,
                                                    int day, int hour, int min,
                                                    int sec) {
  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = min;
  tm.tm_sec = sec;
  tm.tm_isdst = -1;
  const std::time_t t = std::mktime(&tm);
  return std::chrono::system_clock::from_time_t(t);
}

void testSessionLock(const std::filesystem::path &scratch) {
  const auto worldDir = scratch / "session_lock_world";
  std::error_code ec;
  std::filesystem::remove_all(worldDir, ec);

  // Non-existent dir/lock: read-only probe returns false and does not create files.
  assert(!SessionLock::isLockedByOther(worldDir));
  assert(!std::filesystem::exists(worldDir / "session.lock"));

  std::string err;
  auto lock1 = SessionLock::acquire(worldDir, &err);
  assert(lock1.has_value());
  assert(lock1->isLocked());
  assert(std::filesystem::exists(worldDir / "session.lock"));

  // Second acquire in same process must fail without disturbing lock1.
  err.clear();
  auto lock2 = SessionLock::acquire(worldDir, &err);
  assert(!lock2.has_value());
  assert(!err.empty());
  assert(lock1->isLocked());
  assert(SessionLock::isLockedByOther(worldDir));

  // Move semantics transfer ownership cleanly.
  SessionLock moved = std::move(*lock1);
  assert(!lock1->isLocked());
  assert(moved.isLocked());
  assert(SessionLock::isLockedByOther(worldDir));

  moved.release();
  assert(!moved.isLocked());
  assert(!SessionLock::isLockedByOther(worldDir));

  // Windows locks the first byte against reads from a second handle.
  // Verify the marker after releasing the lock, before any other writer.
  const std::string marker = readWholeFile(worldDir / "session.lock");
  assert(marker == "\xE2\x98\x83");

  auto lock3 = SessionLock::acquire(worldDir, &err);
  assert(lock3.has_value());
  lock3->release();

#ifndef _WIN32
  // Cross-process fcntl exclusion verification via fork().
  int readyPipe[2]{-1, -1};
  int donePipe[2]{-1, -1};
  assert(::pipe(readyPipe) == 0);
  assert(::pipe(donePipe) == 0);

  const pid_t pid = ::fork();
  assert(pid >= 0);
  if (pid == 0) {
    ::close(readyPipe[0]);
    ::close(donePipe[1]);
    std::string childErr;
    auto childLock = SessionLock::acquire(worldDir, &childErr);
    const char ok = childLock.has_value() ? '1' : '0';
    const ssize_t w = ::write(readyPipe[1], &ok, 1);
    char sig = 0;
    const ssize_t r = ::read(donePipe[0], &sig, 1);
    if (childLock)
      childLock->release();
    ::close(readyPipe[1]);
    ::close(donePipe[0]);
    std::_Exit((ok == '1' && w == 1 && r >= 0) ? 0 : 1);
  }

  ::close(readyPipe[1]);
  ::close(donePipe[0]);
  char childReady = 0;
  assert(::read(readyPipe[0], &childReady, 1) == 1);
  assert(childReady == '1');
  ::close(readyPipe[0]);

  assert(SessionLock::isLockedByOther(worldDir));
  std::string crossErr;
  auto blocked = SessionLock::acquire(worldDir, &crossErr);
  assert(!blocked.has_value());
  assert(!crossErr.empty());

  const char releaseByte = 'x';
  assert(::write(donePipe[1], &releaseByte, 1) == 1);
  ::close(donePipe[1]);

  int status = 0;
  assert(::waitpid(pid, &status, 0) == pid);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

  assert(!SessionLock::isLockedByOther(worldDir));
  auto reacquired = SessionLock::acquire(worldDir, &crossErr);
  assert(reacquired.has_value());
  reacquired->release();
#endif
}

void testLoggerAndRotation(const std::filesystem::path &scratch) {
  const auto logDir = scratch / "logs";
  std::error_code ec;
  std::filesystem::remove_all(logDir, ec);

  // Format check without ANSI colors.
  const auto tp1 = makeLocalTime(2026, 12, 5, 15, 30, 1);
  const std::string formatted = ServerLogger::formatLine(
      tp1, "ServerMain", LogLevel::Info, "Starting TuffMC", false);
  assert(formatted == "[15:30:01] [ServerMain/INFO]: Starting TuffMC");

  // Format check with ANSI colors.
  const std::string colored = ServerLogger::formatLine(
      tp1, "Server thread", LogLevel::Error, "Boom", true);
  assert(colored.find("\x1b[") != std::string::npos);
  assert(colored.find("[15:30:01] [Server thread/ERROR]: Boom") !=
         std::string::npos);

  auto currentTp = makeLocalTime(2026, 12, 5, 15, 30, 1);
  std::vector<std::string> consoleLines;

  {
    LoggerOptions opts;
    opts.minLevel = LogLevel::Info;
    opts.color = ColorMode::Always; // File sink must remain plain-text!
    opts.logDir = logDir;
    opts.rotateDaily = true;
    opts.compressRotated = true;
    opts.maxFiles = 2;
    opts.consoleOutput = false;
    opts.nowFn = [&currentTp]() { return currentTp; };
    opts.consoleSink = [&consoleLines](std::string_view line) {
      consoleLines.emplace_back(line);
    };

    ServerLogger logger(opts);
    logger.debug("Server thread", "should be filtered");
    logger.info("Server thread", "Starting minecraft server version 26.1");
    logger.warn("Server thread", "Offline mode warning");
    assert(consoleLines.size() == 2);
    assert(consoleLines[0].find("\x1b[") != std::string::npos);

    logger.setLevel(LogLevel::Debug);
    logger.debug("Worker-1", "debug enabled");
    assert(consoleLines.size() == 3);

    const std::string latestBeforeRotate = readWholeFile(logDir / "latest.log");
    assert(latestBeforeRotate.find("\x1b[") == std::string::npos);
    assert(latestBeforeRotate.find(
               "[15:30:01] [Server thread/INFO]: Starting minecraft server "
               "version 26.1") != std::string::npos);
    assert(latestBeforeRotate.find(
               "[15:30:01] [Server thread/WARN]: Offline mode warning") !=
           std::string::npos);
    assert(latestBeforeRotate.find(
               "[15:30:01] [Worker-1/DEBUG]: debug enabled") !=
           std::string::npos);

    // Explicit rotation -> 2026-12-05-1.log.gz
    std::string rotErr;
    assert(logger.rotateNow(&rotErr));
    const auto arch1 = logDir / "2026-12-05-1.log.gz";
    assert(std::filesystem::exists(arch1));
    assert(gunzipFile(arch1) == latestBeforeRotate);

    // Midnight date change -> rotates into 2026-12-05-2.log.gz automatically!
    logger.info("Server thread", "Day 1 tail");
    currentTp = makeLocalTime(2026, 12, 6, 0, 0, 5);
    logger.info("Server thread", "Day 2 start");

    const auto arch2 = logDir / "2026-12-05-2.log.gz";
    assert(std::filesystem::exists(arch2));
    assert(gunzipFile(arch2).find("Day 1 tail") != std::string::npos);
    const std::string day2Content = readWholeFile(logDir / "latest.log");
    assert(day2Content.find("Day 2 start") != std::string::npos);
    assert(day2Content.find("Day 1 tail") == std::string::npos);

    // Trigger one more rotation to verify maxFiles = 2 pruning.
    assert(logger.rotateNow(&rotErr));
    const auto arch3 = logDir / "2026-12-06-1.log.gz";
    assert(std::filesystem::exists(arch3));
    assert(!std::filesystem::exists(arch1));
    assert(std::filesystem::exists(arch2));
  }

  // Async logger mode drains cleanly on flush/dtor.
  {
    LoggerOptions asyncOpts;
    asyncOpts.logDir = logDir;
    asyncOpts.rotateDaily = false;
    asyncOpts.consoleOutput = false;
    asyncOpts.async = true;
    ServerLogger asyncLogger(asyncOpts);
    asyncLogger.info("AsyncThread", "queued message 1");
    asyncLogger.error("AsyncThread", "queued message 2");
    asyncLogger.flush();
    const std::string content = readWholeFile(logDir / "latest.log");
    assert(content.find("[AsyncThread/INFO]: queued message 1") !=
           std::string::npos);
    assert(content.find("[AsyncThread/ERROR]: queued message 2") !=
           std::string::npos);
  }
}

void testLangTranslator(const std::filesystem::path &scratch) {
  LangTranslator lang;

  // Built-in fallback checks across required command families.
  assert(lang.translate("commands.tick.rate.success", {"20"}) ==
         "Set the target tick rate to 20 per second");
  assert(lang.translate("commands.time.query.gametime", {"1234"}) ==
         "The game time is 1234 tick(s)");
  assert(lang.translate("commands.op.success", {"Steve"}) ==
         "Made Steve a server operator");
  assert(lang.translate("commands.deop.success", {"Steve"}) ==
         "Made Steve no longer a server operator");
  assert(lang.translate("commands.whitelist.add.success", {"Alex"}) ==
         "Added Alex to the whitelist");
  assert(lang.translate("commands.ban.success", {"Griefer", "TNT"}) ==
         "Banned Griefer: TNT");
  assert(lang.translate("commands.kick.success", {"Bob", "AFK"}) ==
         "Kicked Bob: AFK");
  assert(lang.translate("commands.save.success") == "Saved the game");
  assert(lang.translate("commands.stop.stopping") == "Stopping the server");
  assert(lang.translate("commands.gamerule.query",
                        {"doDaylightCycle", "true"}) ==
         "Game rule doDaylightCycle is currently set to: true");
  assert(lang.translate("commands.tuff.status", {"20.0", "1.2", "64", "10"}) ==
         "TuffMC Status: TPS 20.0 | MSPT 1.2 ms | Chunks 64 | Entities 10");

  // Positional %1$s / %2$s and %% escaping.
  assert(LangTranslator::formatTemplate("Swapped %2$s before %1$s (100%%)",
                                        {"first", "second"}) ==
         "Swapped second before first (100%)");
  assert(LangTranslator::formatTemplate("Missing %3$s and %s", {"only"}) ==
         "Missing %3$s and only");

  // Load en_us.json override from disk while preserving untouched built-ins.
  const auto langPath = scratch / "en_us.json";
  {
    std::ofstream out(langPath, std::ios::binary | std::ios::trunc);
    out << R"({
      "commands.stop.stopping": "Shutting down %1$s cleanly",
      "custom.greeting": "Hello %s from %2$s"
    })";
  }
  std::string err;
  assert(lang.loadFromJsonFile(langPath, &err));
  assert(lang.translate("commands.stop.stopping", {"TuffMC"}) ==
         "Shutting down TuffMC cleanly");
  assert(lang.translate("custom.greeting", {"Steve", "Overworld"}) ==
         "Hello Steve from Overworld");
  assert(lang.translate("commands.save.saving") ==
         "Saving the game (this may take a moment!)");
}

void testServerConsoleNonTtyAndHistory(const std::filesystem::path &scratch) {
  const auto historyPath = scratch / ".tuff_console_history";
  std::error_code ec;
  std::filesystem::remove(historyPath, ec);

#ifndef _WIN32
  int inPipe[2]{-1, -1};
  int outPipe[2]{-1, -1};
  assert(::pipe(inPipe) == 0);
  assert(::pipe(outPipe) == 0);

  std::atomic<int> shutdownTriggers{0};
  {
    ConsoleOptions opts;
    opts.lineEditing = LineEditingMode::Auto; // Pipe -> non-TTY automatically.
    opts.historyFile = historyPath;
    opts.posixInputFd = inPipe[0];
    opts.posixOutputFd = outPipe[1];
    opts.onShutdownRequest = [&shutdownTriggers]() {
      shutdownTriggers.fetch_add(1, std::memory_order_relaxed);
    };

    ServerConsole console(opts);
    assert(!console.isTtyMode());

    const std::string input = "time query gametime\nsay hello world\n";
    assert(::write(inPipe[1], input.data(), input.size()) ==
           static_cast<ssize_t>(input.size()));
    ::close(inPipe[1]); // Close write end -> real EOF on pipe!
    inPipe[1] = -1;

    // Wait up to 2s for reader thread to reach EOF.
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!console.eofReached() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    assert(console.eofReached());
    // Non-TTY EOF must NOT request server shutdown!
    assert(shutdownTriggers.load() == 0);

    std::string line;
    assert(console.next(line) && line == "time query gametime");
    assert(console.next(line) && line == "say hello world");
    assert(!console.next(line));

    console.printLogLine("[15:30:01] [Server thread/INFO]: Done!");
    console.stop();
  }
  ::close(inPipe[0]);
  ::close(outPipe[1]);

  char outBuf[256]{};
  const ssize_t nRead = ::read(outPipe[0], outBuf, sizeof(outBuf));
  ::close(outPipe[0]);
  assert(nRead > 0);
  assert(std::string(outBuf, static_cast<std::size_t>(nRead)) ==
         "[15:30:01] [Server thread/INFO]: Done!\n");

  // Verify history saved and reloaded.
  assert(std::filesystem::exists(historyPath));
  {
    ConsoleOptions opts2;
    opts2.autoStart = false;
    opts2.lineEditing = LineEditingMode::Off;
    opts2.historyFile = historyPath;
    ServerConsole console2(opts2);
    const auto hist = console2.historySnapshot();
    assert(hist.size() == 2);
    assert(hist[0] == "time query gametime");
    assert(hist[1] == "say hello world");
  }
#endif

#ifdef __linux__
  // Bonus: real pseudo-terminal (PTY) test for raw-mode line editing,
  // prompt-safe printLogLine redraw, Tab completion, and Ctrl+C hook!
  const int masterFd = ::posix_openpt(O_RDWR | O_NOCTTY);
  if (masterFd >= 0 && ::grantpt(masterFd) == 0 && ::unlockpt(masterFd) == 0) {
    char slaveName[128]{};
    if (::ptsname_r(masterFd, slaveName, sizeof(slaveName)) == 0) {
      const int slaveFd = ::open(slaveName, O_RDWR | O_NOCTTY);
      assert(slaveFd >= 0);

      std::atomic<int> ttyShutdowns{0};
      ConsoleOptions ttyOpts;
      ttyOpts.lineEditing = LineEditingMode::Auto;
      ttyOpts.posixInputFd = slaveFd;
      ttyOpts.posixOutputFd = slaveFd;
      ttyOpts.onShutdownRequest = [&ttyShutdowns]() {
        ttyShutdowns.fetch_add(1, std::memory_order_relaxed);
      };
      ttyOpts.tabCompleter = [](std::string_view buf, std::size_t) {
        std::vector<std::string> out;
        if (buf == "st")
          out.emplace_back("stop");
        return out;
      };

      ServerConsole ttyConsole(ttyOpts);
      assert(ttyConsole.isTtyMode());

      (void)::fcntl(masterFd, F_SETFL, O_NONBLOCK);
      auto drainMaster = [masterFd]() {
        std::string out;
        char buf[512];
        for (;;) {
          const ssize_t r = ::read(masterFd, buf, sizeof(buf));
          if (r <= 0)
            break;
          out.append(buf, static_cast<std::size_t>(r));
        }
        return out;
      };

      // Type "st", Tab -> completes to "stop", then log line, then Enter.
      const char *part1 = "st\t";
      assert(::write(masterFd, part1, 3) == 3);
      std::this_thread::sleep_for(std::chrono::milliseconds(40));
      (void)drainMaster();
      ttyConsole.printLogLine("[15:30:02] [Server thread/INFO]: Log during edit");
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      const std::string ptyOut = drainMaster();
      assert(ptyOut.find("Log during edit") != std::string::npos);
      assert(ptyOut.find("> stop") != std::string::npos);

      const char enter = '\r';
      assert(::write(masterFd, &enter, 1) == 1);

      const auto waitDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
      std::string cmd;
      while (!ttyConsole.next(cmd) &&
             std::chrono::steady_clock::now() < waitDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      assert(cmd == "stop");

      // Test cursor Left, insert, Backspace, Delete, and Up-arrow history.
      // Type "abce", Left ("\x1b[D"), insert "d" -> "abcde", Enter.
      const std::string_view editSeq = "abce\x1b[Dd\r";
      assert(::write(masterFd, editSeq.data(), editSeq.size()) ==
             static_cast<ssize_t>(editSeq.size()));
      cmd.clear();
      const auto waitDeadline2 =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!ttyConsole.next(cmd) &&
             std::chrono::steady_clock::now() < waitDeadline2) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      assert(cmd == "abcde");

      // Up arrow recalls "abcde", Backspace removes 'e' -> "abcd",
      // two Left arrows move before 'c', Delete removes 'c' -> "abd", Enter.
      const std::string_view histSeq = "\x1b[A\x7f\x1b[D\x1b[D\x1b[3~\r";
      assert(::write(masterFd, histSeq.data(), histSeq.size()) ==
             static_cast<ssize_t>(histSeq.size()));
      cmd.clear();
      const auto waitDeadline3 =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!ttyConsole.next(cmd) &&
             std::chrono::steady_clock::now() < waitDeadline3) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      assert(cmd == "abd");

      // Ctrl+C (0x03) triggers onShutdownRequest.
      const char ctrlC = 0x03;
      assert(::write(masterFd, &ctrlC, 1) == 1);
      const auto sigDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (ttyShutdowns.load() == 0 &&
             std::chrono::steady_clock::now() < sigDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      assert(ttyShutdowns.load() == 1);

      ttyConsole.stop();
      ::close(slaveFd);
    }
    ::close(masterFd);
  }
#endif

  // S5B-P0-16: stop() on an open, idle pipe MUST return promptly (never hang waiting for stdin).
#ifndef _WIN32
  {
    int idlePipe[2]{-1, -1};
    assert(::pipe(idlePipe) == 0);
    ConsoleOptions idleOpts;
    idleOpts.lineEditing = LineEditingMode::Off;
    idleOpts.posixInputFd = idlePipe[0];
    ServerConsole idleConsole(idleOpts);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto t0 = std::chrono::steady_clock::now();
    idleConsole.stop();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
            .count();
    assert(elapsedMs < 1000);
    ::close(idlePipe[0]);
    ::close(idlePipe[1]);
  }
#else
  {
    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    HANDLE hOutRead = nullptr;
    HANDLE hOutWrite = nullptr;
    assert(CreatePipe(&hRead, &hWrite, nullptr, 0) != 0);
    assert(CreatePipe(&hOutRead, &hOutWrite, nullptr, 0) != 0);
    {
      ConsoleOptions winOpts;
      winOpts.lineEditing = LineEditingMode::Auto;
      winOpts.winInputHandle = hRead;
      winOpts.winOutputHandle = hOutWrite;
      ServerConsole winConsole(winOpts);
      assert(!winConsole.isTtyMode());

      const std::string cmd = "list\n";
      DWORD written = 0;
      assert(WriteFile(hWrite, cmd.data(), static_cast<DWORD>(cmd.size()),
                       &written, nullptr) != 0);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(2);
      std::string line;
      while (!winConsole.next(line) &&
             std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      assert(line == "list");

      // Leave write end open with no further input: stop() MUST NOT block!
      const auto t0 = std::chrono::steady_clock::now();
      winConsole.stop();
      const auto elapsedMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - t0)
              .count();
      assert(elapsedMs < 1000);
    }
    CloseHandle(hRead);
    CloseHandle(hWrite);
    CloseHandle(hOutRead);
    CloseHandle(hOutWrite);
  }
#endif
}

void testShutdownCoordinator(const std::filesystem::path &scratch) {
  const auto logDir = scratch / "shutdown_logs";
  std::error_code ec;
  std::filesystem::remove_all(logDir, ec);

  // 1. Signal handler state machine: 1st signal -> stop, 2nd signal -> forceAbort.
  resetSignalStateForTest();
  installSignalHandlers();
  assert(!isStopRequested());
  assert(!isForceAbortRequested());
  handleSignalForTest(SIGINT);
  assert(isStopRequested());
  assert(!isForceAbortRequested());
  handleSignalForTest(SIGINT);
  assert(isStopRequested());
  assert(isForceAbortRequested());
  resetSignalStateForTest();
  uninstallSignalHandlers();

  // 2. Normal full sequence in exact vanilla order.
  {
    LoggerOptions lopts;
    lopts.logDir = logDir / "normal";
    lopts.consoleOutput = false;
    lopts.rotateDaily = false;
    ServerLogger logger(lopts);

    std::vector<ShutdownStage> executed;
    ShutdownCallbacks cb;
    cb.rejectConnections = [&] {
      executed.push_back(ShutdownStage::RejectConnections);
    };
    cb.savePlayers = [&] { executed.push_back(ShutdownStage::SavePlayers); };
    cb.disconnectPlayers = [&] {
      executed.push_back(ShutdownStage::DisconnectPlayers);
    };
    cb.drainTickets = [&] {
      executed.push_back(ShutdownStage::SaveWorldsDrainTickets);
    };
    cb.flushChunks = [&] {
      executed.push_back(ShutdownStage::SaveWorldsFlushChunks);
    };
    cb.saveSavedData = [&] {
      executed.push_back(ShutdownStage::SaveWorldsSaveSavedData);
    };
    cb.releaseLock = [&] { executed.push_back(ShutdownStage::ReleaseLock); };

    ShutdownOptions sopts;
    sopts.logger = &logger;
    const ShutdownReport report = ShutdownCoordinator::run(cb, sopts);

    assert(report.allCompleted());
    assert(!report.forcedAbort);
    assert(!report.timedOut);
    assert(report.skippedErrorStages().empty());
    assert(executed.size() == 7);
    assert(executed[0] == ShutdownStage::RejectConnections);
    assert(executed[1] == ShutdownStage::SavePlayers);
    assert(executed[2] == ShutdownStage::DisconnectPlayers);
    assert(executed[3] == ShutdownStage::SaveWorldsDrainTickets);
    assert(executed[4] == ShutdownStage::SaveWorldsFlushChunks);
    assert(executed[5] == ShutdownStage::SaveWorldsSaveSavedData);
    assert(executed[6] == ShutdownStage::ReleaseLock);

    const std::string logText = readWholeFile(logger.latestLogPath());
    assert(logText.find("Stopping server") != std::string::npos);
    assert(logText.find("Saving players") != std::string::npos);
    assert(logText.find("Saving worlds") != std::string::npos);
    assert(logText.find("Saving worlds took") != std::string::npos);
  }

  // 3. Read-only mode skips all write stages cleanly.
  {
    std::vector<ShutdownStage> executed;
    ShutdownCallbacks cb;
    cb.rejectConnections = [&] {
      executed.push_back(ShutdownStage::RejectConnections);
    };
    cb.savePlayers = [&] { executed.push_back(ShutdownStage::SavePlayers); };
    cb.disconnectPlayers = [&] {
      executed.push_back(ShutdownStage::DisconnectPlayers);
    };
    cb.drainTickets = [&] {
      executed.push_back(ShutdownStage::SaveWorldsDrainTickets);
    };
    cb.flushChunks = [&] {
      executed.push_back(ShutdownStage::SaveWorldsFlushChunks);
    };
    cb.saveSavedData = [&] {
      executed.push_back(ShutdownStage::SaveWorldsSaveSavedData);
    };
    cb.releaseLock = [&] { executed.push_back(ShutdownStage::ReleaseLock); };

    ShutdownOptions sopts;
    sopts.readOnly = true;
    const ShutdownReport report = ShutdownCoordinator::run(cb, sopts);

    assert(report.allCompleted());
    assert(report.readOnly);
    assert(report.skippedErrorStages().empty());
    assert(executed.size() == 3);
    assert(executed[0] == ShutdownStage::RejectConnections);
    assert(executed[1] == ShutdownStage::DisconnectPlayers);
    assert(executed[2] == ShutdownStage::ReleaseLock);
    assert(report.stages[1].status == StageStatus::SkippedReadOnly);
    assert(report.stages[3].status == StageStatus::SkippedReadOnly);
    assert(report.stages[4].status == StageStatus::SkippedReadOnly);
    assert(report.stages[5].status == StageStatus::SkippedReadOnly);
  }

  // 4. Double-Ctrl+C triggers forceAbort mid-shutdown:
  // current SavePlayers atomic write finishes uninterrupted, remaining stages
  // before ReleaseLock are skipped and logged as ERROR, and ReleaseLock runs!
  {
    resetSignalStateForTest();
    handleSignalForTest(SIGINT); // 1st Ctrl+C

    LoggerOptions lopts;
    lopts.logDir = logDir / "abort";
    lopts.consoleOutput = false;
    lopts.rotateDaily = false;
    ServerLogger logger(lopts);

    std::vector<ShutdownStage> executed;
    bool atomicPlayerWriteFinished = false;

    ShutdownCallbacks cb;
    cb.rejectConnections = [&] {
      executed.push_back(ShutdownStage::RejectConnections);
    };
    cb.savePlayers = [&] {
      executed.push_back(ShutdownStage::SavePlayers);
      handleSignalForTest(SIGINT); // 2nd Ctrl+C arrives during SavePlayers!
      atomicPlayerWriteFinished = true;
    };
    cb.disconnectPlayers = [&] {
      executed.push_back(ShutdownStage::DisconnectPlayers);
    };
    cb.drainTickets = [&] {
      executed.push_back(ShutdownStage::SaveWorldsDrainTickets);
    };
    cb.flushChunks = [&] {
      executed.push_back(ShutdownStage::SaveWorldsFlushChunks);
    };
    cb.saveSavedData = [&] {
      executed.push_back(ShutdownStage::SaveWorldsSaveSavedData);
    };
    cb.releaseLock = [&] { executed.push_back(ShutdownStage::ReleaseLock); };

    ShutdownOptions sopts;
    sopts.logger = &logger;
    const ShutdownReport report = ShutdownCoordinator::run(cb, sopts);

    assert(atomicPlayerWriteFinished);
    assert(report.forcedAbort);
    assert(!report.allCompleted());
    assert(executed.size() == 3);
    assert(executed[0] == ShutdownStage::RejectConnections);
    assert(executed[1] == ShutdownStage::SavePlayers);
    assert(executed[2] == ShutdownStage::ReleaseLock);

    const auto skipped = report.skippedErrorStages();
    assert(skipped.size() == 4);
    assert(skipped[0] == ShutdownStage::DisconnectPlayers);
    assert(skipped[1] == ShutdownStage::SaveWorldsDrainTickets);
    assert(skipped[2] == ShutdownStage::SaveWorldsFlushChunks);
    assert(skipped[3] == ShutdownStage::SaveWorldsSaveSavedData);

    const std::string logText = readWholeFile(logger.latestLogPath());
    assert(logText.find("[Server thread/ERROR]: Force abort requested") !=
           std::string::npos);
    resetSignalStateForTest();
  }

  // 5. Timeout between stages logs ERROR and still runs ReleaseLock.
  {
    LoggerOptions lopts;
    lopts.logDir = logDir / "timeout";
    lopts.consoleOutput = false;
    lopts.rotateDaily = false;
    ServerLogger logger(lopts);

    std::vector<ShutdownStage> executed;
    ShutdownCallbacks cb;
    cb.rejectConnections = [&] {
      executed.push_back(ShutdownStage::RejectConnections);
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    };
    cb.savePlayers = [&] { executed.push_back(ShutdownStage::SavePlayers); };
    cb.releaseLock = [&] { executed.push_back(ShutdownStage::ReleaseLock); };

    ShutdownOptions sopts;
    sopts.timeoutSeconds = 0.01;
    sopts.logger = &logger;
    const ShutdownReport report = ShutdownCoordinator::run(cb, sopts);

    assert(report.timedOut);
    assert(!report.allCompleted());
    assert(executed.size() == 2);
    assert(executed[0] == ShutdownStage::RejectConnections);
    assert(executed[1] == ShutdownStage::ReleaseLock);
    const std::string logText = readWholeFile(logger.latestLogPath());
    assert(logText.find("[Server thread/ERROR]: Shutdown timeout exceeded") !=
           std::string::npos);
  }
}

} // namespace

int main(int argc, char **argv) {
  const std::filesystem::path scratch =
      argc > 1 ? std::filesystem::path(argv[1])
               : (std::filesystem::temp_directory_path() /
                  "tuff-server-runtime-ux-test");
  std::error_code ec;
  std::filesystem::create_directories(scratch, ec);

  testSessionLock(scratch);
  testLoggerAndRotation(scratch);
  testLangTranslator(scratch);
  testServerConsoleNonTtyAndHistory(scratch);
  testShutdownCoordinator(scratch);

  std::cout << "server_runtime_ux_test: ALL PASSED\n";
  return 0;
}
