#pragma once
/// @file console_input.hpp
/// @brief TTY-safe interactive server console (`ServerConsole`) with POSIX termios /
/// Windows console raw-mode line editing, history persistence, Tab completion, Ctrl+C
/// shutdown hook, prompt-safe `printLogLine()`, and resilient non-TTY pipe reader.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace tuff::server {

enum class LineEditingMode : std::uint8_t {
  Auto = 0,
  On = 1,
  Off = 2,
};

struct ConsoleOptions {
  LineEditingMode lineEditing = LineEditingMode::Auto;
  std::string prompt = "> ";
  std::filesystem::path historyFile;
  std::size_t maxHistory = 500;
  bool autoStart = true;

  /// Optional immediate callback when a complete line is entered (lines are also
  /// queued for `next()`).
  std::function<void(std::string_view line)> onLine;
  /// Invoked when Ctrl+C is pressed in TTY raw mode. Never invoked on non-TTY EOF.
  std::function<void()> onShutdownRequest;
  /// Optional Tab completion hook: `(lineBuffer, cursorBytePos) -> candidates`.
  std::function<std::vector<std::string>(std::string_view buffer,
                                         std::size_t cursorBytePos)>
      tabCompleter;

  /// Override POSIX file descriptors (`< 0` uses `STDIN_FILENO` / `STDOUT_FILENO`).
  int posixInputFd = -1;
  int posixOutputFd = -1;

  /// Override Windows `HANDLE`s (`nullptr` uses `STD_INPUT_HANDLE` / `STD_OUTPUT_HANDLE`).
  void *winInputHandle = nullptr;
  void *winOutputHandle = nullptr;
};

class ServerConsole {
public:
  explicit ServerConsole(ConsoleOptions options = {});
  ~ServerConsole();

  ServerConsole(const ServerConsole &) = delete;
  ServerConsole &operator=(const ServerConsole &) = delete;

  void start();
  void stop() noexcept;

  /// Pop next complete input line (returns `false` if queue is empty).
  bool next(std::string &line);

  /// Thread-safe log printer: in active TTY mode, clears current prompt line,
  /// prints `formattedLine`, and cleanly redraws `> <current_input>` with cursor.
  void printLogLine(std::string_view formattedLine);

  bool isTtyMode() const noexcept { return ttyMode_; }
  bool eofReached() const noexcept { return eofReached_.load(std::memory_order_acquire); }
  bool isRunning() const noexcept { return running_.load(std::memory_order_acquire); }

  std::vector<std::string> historySnapshot() const;

  static bool isStdinTty() noexcept;
  static bool isStdoutTty() noexcept;

private:
  void run();
  void runNonTty();
  void runTty();

  void pushCompletedLine(std::string line);
  void loadHistory();
  void saveHistory() const;
  void addHistoryEntry(const std::string &line);

  void writeOutputRaw(std::string_view text);
  void redrawPromptLocked();
  void clearPromptLocked();
  void handleTabLocked();

  ConsoleOptions options_;
  bool ttyMode_ = false;
  int inputFd_ = -1;
  int outputFd_ = -1;

  mutable std::mutex queueMutex_;
  std::deque<std::string> pending_;

  mutable std::mutex ioMutex_;
  std::string currentInput_;
  std::size_t cursorPos_ = 0;
  std::vector<std::string> history_;
  std::size_t historyIndex_ = 0; // == history_.size() when editing fresh draft
  std::string draftInput_;
  bool promptVisible_ = false;
  bool historyDirty_ = false;

  std::atomic<bool> started_{false};
  std::atomic<bool> stopping_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> eofReached_{false};

#ifndef _WIN32
  int wakePipe_[2]{-1, -1};
  struct TermiosState;
  TermiosState *savedTermios_ = nullptr;
#else
  void *inputHandle_ = nullptr;
  void *outputHandle_ = nullptr;
  void *stopEvent_ = nullptr;
  std::mutex winThreadMutex_;
  void *workerThreadHandle_ = nullptr;
#endif
  std::thread worker_;
};

} // namespace tuff::server
