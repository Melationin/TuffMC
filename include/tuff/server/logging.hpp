#pragma once
/// @file logging.hpp
/// @brief Vanilla 26.1-aligned structured server logger (`[HH:MM:SS] [thread/LEVEL]: msg`),
/// daily gzip log rotation (`logs/YYYY-MM-DD-N.log.gz`), prompt-safe console sink,
/// and `en_us.json` command message translator (`LangTranslator`).

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace tuff::server {

enum class LogLevel : std::uint8_t {
  Trace = 0,
  Debug = 1,
  Info = 2,
  Warn = 3,
  Error = 4,
};

enum class ColorMode : std::uint8_t {
  Auto = 0,
  Always = 1,
  Never = 2,
};

/// Uppercase level string (`TRACE`, `DEBUG`, `INFO`, `WARN`, `ERROR`).
std::string_view logLevelName(LogLevel level) noexcept;

/// Case-insensitive parser for `trace|debug|info|warn|warning|error`.
std::optional<LogLevel> parseLogLevel(std::string_view text) noexcept;

/// Set/get the default thread label for the calling thread (defaults to `"Server thread"`).
void setCurrentThreadName(std::string_view name);
std::string_view currentThreadName() noexcept;

struct LoggerOptions {
  LogLevel minLevel = LogLevel::Info;
  ColorMode color = ColorMode::Auto;
  /// When non-empty, writes plain-text logs to `<logDir>/latest.log`.
  std::filesystem::path logDir;
  bool rotateDaily = true;
  bool compressRotated = true;
  /// Maximum number of rotated archives to keep (`0` = keep all).
  std::size_t maxFiles = 30;
  /// Write to stdout when `consoleSink` is not set.
  bool consoleOutput = true;
  /// Dispatch file/console writes on a dedicated background worker thread.
  bool async = false;
  /// Optional clock source (defaults to `std::chrono::system_clock::now`).
  std::function<std::chrono::system_clock::time_point()> nowFn;
  /// Optional console output / prompt-redraw hook (e.g. `ServerConsole::printLogLine`).
  std::function<void(std::string_view formattedConsoleLine)> consoleSink;
};

class ServerLogger {
public:
  explicit ServerLogger(LoggerOptions options = {});
  ~ServerLogger();

  ServerLogger(const ServerLogger &) = delete;
  ServerLogger &operator=(const ServerLogger &) = delete;

  void setLevel(LogLevel level) noexcept;
  LogLevel level() const noexcept;

  /// Replace or clear the console output sink (e.g. attach/detach `ServerConsole`).
  void setConsoleSink(std::function<void(std::string_view)> sink);

  void log(LogLevel level, std::string_view threadName, std::string_view message);
  void log(LogLevel level, std::string_view message);

  void trace(std::string_view message);
  void trace(std::string_view threadName, std::string_view message);
  void debug(std::string_view message);
  void debug(std::string_view threadName, std::string_view message);
  void info(std::string_view message);
  void info(std::string_view threadName, std::string_view message);
  void warn(std::string_view message);
  void warn(std::string_view threadName, std::string_view message);
  void error(std::string_view message);
  void error(std::string_view threadName, std::string_view message);

  /// Drain async queue (if enabled) and flush `latest.log`.
  void flush();

  /// Rotate `latest.log` immediately into `YYYY-MM-DD-N.log[.gz]` and reopen a fresh `latest.log`.
  bool rotateNow(std::string *outError = nullptr);

  /// Format a single log line as `[HH:MM:SS] [threadName/LEVEL]: message`.
  static std::string formatLine(std::chrono::system_clock::time_point tp,
                                std::string_view threadName, LogLevel level,
                                std::string_view message,
                                bool ansiColor = false);

  const std::filesystem::path &latestLogPath() const noexcept { return latestLogPath_; }
  bool isColorEnabled() const noexcept { return colorEnabled_; }

private:
  struct PendingRecord {
    std::chrono::system_clock::time_point timestamp;
    LogLevel level;
    std::string threadName;
    std::string message;
  };

  void emitRecord(const PendingRecord &rec);
  void ensureFileOpenedLocked(const std::string &todayDate);
  bool rotateCurrentFileLocked(const std::string &archiveDate,
                               std::string *outError);
  void pruneOldArchivesLocked();
  void workerLoop();

  LoggerOptions options_;
  bool colorEnabled_ = false;
  std::filesystem::path latestLogPath_;
  std::ofstream logStream_;
  std::string currentLogDate_;
  std::function<void(std::string_view)> consoleSink_;

  mutable std::mutex mutex_;
  std::condition_variable queueCv_;
  std::deque<PendingRecord> queue_;
  bool stopping_ = false;
  std::thread worker_;
};

/// Translates vanilla command/server translation keys using an optional `en_us.json`
/// overlay on top of a built-in 26.1 fallback table, substituting `%s`, `%1$s`, and `%%`.
class LangTranslator {
public:
  LangTranslator();

  /// Load key->template pairs from a Minecraft `en_us.json` file (overriding built-in keys).
  bool loadFromJsonFile(const std::filesystem::path &enUsJsonPath,
                        std::string *outError = nullptr);

  /// Parse JSON object string `{ "key": "template", ... }` into the translation table.
  bool loadFromJsonString(std::string_view jsonText,
                          std::string *outError = nullptr);

  /// Lookup template string by key, or `std::nullopt` if unknown.
  std::optional<std::string_view> findTemplate(std::string_view key) const noexcept;

  /// Render `key` with `args`. Falls back to formatting `key` itself if unknown.
  std::string translate(std::string_view key,
                        const std::vector<std::string> &args = {}) const;

  /// Substitute `%s`, `%N$s` (1-based), and `%%` placeholders in `pattern`.
  static std::string formatTemplate(std::string_view pattern,
                                    const std::vector<std::string> &args);

  std::size_t size() const noexcept { return table_.size(); }

private:
  void registerBuiltins();

  std::unordered_map<std::string, std::string> table_;
};

} // namespace tuff::server
