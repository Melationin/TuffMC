#include "tuff/server/logging.hpp"

#include "picojson.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <sstream>
#include <zlib.h>

#ifdef _WIN32
#include <io.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace tuff::server {

namespace {

thread_local std::string gThreadName = "Server thread";

std::tm toLocalTm(std::chrono::system_clock::time_point tp) noexcept {
  const std::time_t t = std::chrono::system_clock::to_time_t(tp);
  std::tm out{};
#ifdef _WIN32
  localtime_s(&out, &t);
#else
  localtime_r(&t, &out);
#endif
  return out;
}

std::string formatDateYmd(std::chrono::system_clock::time_point tp) {
  const std::tm tm = toLocalTm(tp);
  char buf[64]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.tm_year + 1900,
                tm.tm_mon + 1, tm.tm_mday);
  return std::string(buf);
}

bool isStdoutInteractive() noexcept {
#ifdef _WIN32
  if (_isatty(_fileno(stdout)) == 0)
    return false;
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (h == INVALID_HANDLE_VALUE || h == nullptr)
    return false;
  DWORD mode = 0;
  if (!GetConsoleMode(h, &mode))
    return false;
  if ((mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) == 0) {
    (void)SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
  }
  return true;
#else
  return ::isatty(STDOUT_FILENO) != 0;
#endif
}

bool hasNoColorEnv() noexcept {
  const char *val = std::getenv("NO_COLOR");
  return val != nullptr && val[0] != '\0';
}

bool gzipFile(const std::filesystem::path &srcPath,
              const std::filesystem::path &dstPath, std::string *outError) {
  std::ifstream in(srcPath, std::ios::binary);
  if (!in) {
    if (outError)
      *outError = "cannot open log for compression: " + srcPath.string();
    return false;
  }

  const std::filesystem::path tmpDst =
      dstPath.parent_path() / (dstPath.filename().string() + ".tmp");
  std::ofstream out(tmpDst, std::ios::binary | std::ios::trunc);
  if (!out) {
    if (outError)
      *outError = "cannot create compressed log: " + tmpDst.string();
    return false;
  }

  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, MAX_WBITS + 16, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    if (outError)
      *outError = "zlib deflateInit2 failed";
    return false;
  }
  struct DeflateGuard {
    z_stream *s;
    ~DeflateGuard() { deflateEnd(s); }
  } guard{&zs};

  std::array<char, 16384> inBuf{};
  std::array<Bytef, 16384> outBuf{};

  int flush = Z_NO_FLUSH;
  do {
    in.read(inBuf.data(), static_cast<std::streamsize>(inBuf.size()));
    const std::streamsize got = in.gcount();
    flush = in.eof() ? Z_FINISH : Z_NO_FLUSH;
    zs.next_in = reinterpret_cast<Bytef *>(inBuf.data());
    zs.avail_in = static_cast<uInt>(got);

    do {
      zs.next_out = outBuf.data();
      zs.avail_out = static_cast<uInt>(outBuf.size());
      const int rc = deflate(&zs, flush);
      if (rc == Z_STREAM_ERROR) {
        if (outError)
          *outError = "zlib deflate stream error";
        return false;
      }
      const std::size_t have = outBuf.size() - zs.avail_out;
      if (have > 0) {
        out.write(reinterpret_cast<const char *>(outBuf.data()),
                  static_cast<std::streamsize>(have));
        if (!out) {
          if (outError)
            *outError = "failed writing compressed log: " + tmpDst.string();
          return false;
        }
      }
    } while (zs.avail_out == 0);
  } while (flush != Z_FINISH);

  out.flush();
  out.close();
  in.close();

  std::error_code ec;
  std::filesystem::rename(tmpDst, dstPath, ec);
  if (ec) {
    std::filesystem::remove(tmpDst, ec);
    if (outError)
      *outError = "failed to rename compressed log: " + ec.message();
    return false;
  }
  return true;
}

bool isRotatedArchiveName(const std::string &name) {
  // Matches YYYY-MM-DD-N.log or YYYY-MM-DD-N.log.gz
  if (name.size() < 16)
    return false;
  auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
  for (int idx : {0, 1, 2, 3, 5, 6, 8, 9}) {
    if (!isDigit(name[static_cast<std::size_t>(idx)]))
      return false;
  }
  if (name[4] != '-' || name[7] != '-' || name[10] != '-')
    return false;
  return name.ends_with(".log.gz") || name.ends_with(".log");
}

} // namespace

std::string_view logLevelName(LogLevel level) noexcept {
  switch (level) {
  case LogLevel::Trace:
    return "TRACE";
  case LogLevel::Debug:
    return "DEBUG";
  case LogLevel::Info:
    return "INFO";
  case LogLevel::Warn:
    return "WARN";
  case LogLevel::Error:
    return "ERROR";
  }
  return "INFO";
}

std::optional<LogLevel> parseLogLevel(std::string_view text) noexcept {
  std::string lower;
  lower.reserve(text.size());
  for (char ch : text)
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  if (lower == "trace")
    return LogLevel::Trace;
  if (lower == "debug")
    return LogLevel::Debug;
  if (lower == "info")
    return LogLevel::Info;
  if (lower == "warn" || lower == "warning")
    return LogLevel::Warn;
  if (lower == "error" || lower == "err")
    return LogLevel::Error;
  return std::nullopt;
}

void setCurrentThreadName(std::string_view name) {
  if (name.empty())
    gThreadName = "Server thread";
  else
    gThreadName.assign(name);
}

std::string_view currentThreadName() noexcept { return gThreadName; }

ServerLogger::ServerLogger(LoggerOptions options)
    : options_(std::move(options)), consoleSink_(options_.consoleSink) {
  if (!options_.nowFn) {
    options_.nowFn = []() { return std::chrono::system_clock::now(); };
  }
  switch (options_.color) {
  case ColorMode::Always:
    colorEnabled_ = true;
    break;
  case ColorMode::Never:
    colorEnabled_ = false;
    break;
  case ColorMode::Auto:
    colorEnabled_ = isStdoutInteractive() && !hasNoColorEnv();
    break;
  }

  if (!options_.logDir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(options_.logDir, ec);
    latestLogPath_ = options_.logDir / "latest.log";
    const std::string today = formatDateYmd(options_.nowFn());
    std::lock_guard<std::mutex> lock(mutex_);
    if (options_.rotateDaily && std::filesystem::exists(latestLogPath_, ec)) {
      const auto sz = std::filesystem::file_size(latestLogPath_, ec);
      if (!ec && sz > 0) {
        const auto ftime = std::filesystem::last_write_time(latestLogPath_, ec);
        std::string archiveDate = today;
        if (!ec) {
          const auto sysNow = std::chrono::system_clock::now();
          const auto fileNow = std::filesystem::file_time_type::clock::now();
          const auto approxSys =
              sysNow + std::chrono::duration_cast<
                           std::chrono::system_clock::duration>(ftime - fileNow);
          archiveDate = formatDateYmd(approxSys);
        }
        (void)rotateCurrentFileLocked(archiveDate, nullptr);
      }
    }
    ensureFileOpenedLocked(today);
  }

  if (options_.async) {
    worker_ = std::thread([this] { workerLoop(); });
  }
}

ServerLogger::~ServerLogger() {
  if (options_.async) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    queueCv_.notify_all();
    if (worker_.joinable())
      worker_.join();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (logStream_.is_open()) {
    logStream_.flush();
    logStream_.close();
  }
}

void ServerLogger::setLevel(LogLevel level) noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  options_.minLevel = level;
}

LogLevel ServerLogger::level() const noexcept {
  std::lock_guard<std::mutex> lock(mutex_);
  return options_.minLevel;
}

void ServerLogger::setConsoleSink(std::function<void(std::string_view)> sink) {
  std::lock_guard<std::mutex> lock(mutex_);
  consoleSink_ = std::move(sink);
}

std::string ServerLogger::formatLine(std::chrono::system_clock::time_point tp,
                                     std::string_view threadName,
                                     LogLevel level, std::string_view message,
                                     bool ansiColor) {
  const std::tm tm = toLocalTm(tp);
  char timeBuf[32]{};
  std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d:%02d", tm.tm_hour,
                tm.tm_min, tm.tm_sec);
  const std::string_view effectiveThread =
      threadName.empty() ? std::string_view("Server thread") : threadName;
  const std::string_view levelStr = logLevelName(level);

  std::string out;
  out.reserve(32 + effectiveThread.size() + message.size());

  const char *prefixColor = nullptr;
  const char *suffixReset = "\x1b[0m";
  if (ansiColor) {
    switch (level) {
    case LogLevel::Trace:
    case LogLevel::Debug:
      prefixColor = "\x1b[90m";
      break;
    case LogLevel::Info:
      prefixColor = nullptr;
      break;
    case LogLevel::Warn:
      prefixColor = "\x1b[33m";
      break;
    case LogLevel::Error:
      prefixColor = "\x1b[31m";
      break;
    }
  }

  if (prefixColor)
    out.append(prefixColor);

  out.push_back('[');
  out.append(timeBuf);
  out.append("] [");
  out.append(effectiveThread);
  out.push_back('/');
  if (ansiColor && level == LogLevel::Info) {
    out.append("\x1b[32m");
    out.append(levelStr);
    out.append(suffixReset);
  } else {
    out.append(levelStr);
  }
  out.append("]: ");
  out.append(message);

  if (prefixColor)
    out.append(suffixReset);

  return out;
}

void ServerLogger::log(LogLevel level, std::string_view threadName,
                       std::string_view message) {
  const auto now = options_.nowFn();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (static_cast<std::uint8_t>(level) <
        static_cast<std::uint8_t>(options_.minLevel)) {
      return;
    }
    PendingRecord rec{now, level, std::string(threadName),
                      std::string(message)};
    if (options_.async) {
      queue_.push_back(std::move(rec));
      queueCv_.notify_one();
      return;
    }
    emitRecord(rec);
  }
}

void ServerLogger::log(LogLevel level, std::string_view message) {
  log(level, currentThreadName(), message);
}

void ServerLogger::trace(std::string_view message) {
  log(LogLevel::Trace, message);
}
void ServerLogger::trace(std::string_view threadName, std::string_view message) {
  log(LogLevel::Trace, threadName, message);
}
void ServerLogger::debug(std::string_view message) {
  log(LogLevel::Debug, message);
}
void ServerLogger::debug(std::string_view threadName, std::string_view message) {
  log(LogLevel::Debug, threadName, message);
}
void ServerLogger::info(std::string_view message) {
  log(LogLevel::Info, message);
}
void ServerLogger::info(std::string_view threadName, std::string_view message) {
  log(LogLevel::Info, threadName, message);
}
void ServerLogger::warn(std::string_view message) {
  log(LogLevel::Warn, message);
}
void ServerLogger::warn(std::string_view threadName, std::string_view message) {
  log(LogLevel::Warn, threadName, message);
}
void ServerLogger::error(std::string_view message) {
  log(LogLevel::Error, message);
}
void ServerLogger::error(std::string_view threadName, std::string_view message) {
  log(LogLevel::Error, threadName, message);
}

void ServerLogger::emitRecord(const PendingRecord &rec) {
  // Called with mutex_ held.
  const std::string plainLine =
      formatLine(rec.timestamp, rec.threadName, rec.level, rec.message, false);

  if (!latestLogPath_.empty()) {
    const std::string today = formatDateYmd(rec.timestamp);
    if (options_.rotateDaily && !currentLogDate_.empty() &&
        today != currentLogDate_) {
      (void)rotateCurrentFileLocked(currentLogDate_, nullptr);
    }
    ensureFileOpenedLocked(today);
    if (logStream_.is_open()) {
      logStream_.write(plainLine.data(),
                       static_cast<std::streamsize>(plainLine.size()));
      logStream_.put('\n');
      logStream_.flush();
    }
  }

  if (consoleSink_) {
    const std::string consoleLine =
        colorEnabled_ ? formatLine(rec.timestamp, rec.threadName, rec.level,
                                   rec.message, true)
                      : plainLine;
    consoleSink_(consoleLine);
  } else if (options_.consoleOutput) {
    const std::string consoleLine =
        colorEnabled_ ? formatLine(rec.timestamp, rec.threadName, rec.level,
                                   rec.message, true)
                      : plainLine;
    std::ostream &os =
        (rec.level == LogLevel::Error || rec.level == LogLevel::Warn)
            ? std::cerr
            : std::cout;
    os << consoleLine << '\n' << std::flush;
  }
}

void ServerLogger::ensureFileOpenedLocked(const std::string &todayDate) {
  if (latestLogPath_.empty() || logStream_.is_open())
    return;
  std::error_code ec;
  std::filesystem::create_directories(latestLogPath_.parent_path(), ec);
  logStream_.open(latestLogPath_,
                  std::ios::out | std::ios::app | std::ios::binary);
  currentLogDate_ = todayDate;
}

bool ServerLogger::rotateCurrentFileLocked(const std::string &archiveDate,
                                           std::string *outError) {
  if (latestLogPath_.empty()) {
    if (outError)
      *outError = "log directory is not configured";
    return false;
  }
  if (logStream_.is_open()) {
    logStream_.flush();
    logStream_.close();
  }

  std::error_code ec;
  if (!std::filesystem::exists(latestLogPath_, ec)) {
    currentLogDate_ = formatDateYmd(options_.nowFn());
    return true;
  }

  int index = 1;
  std::filesystem::path archivePath;
  for (;;) {
    const std::string base = archiveDate + "-" + std::to_string(index);
    const std::filesystem::path gzCandidate =
        options_.logDir / (base + ".log.gz");
    const std::filesystem::path rawCandidate =
        options_.logDir / (base + ".log");
    if (!std::filesystem::exists(gzCandidate, ec) &&
        !std::filesystem::exists(rawCandidate, ec)) {
      archivePath = options_.compressRotated ? gzCandidate : rawCandidate;
      break;
    }
    ++index;
  }

  if (options_.compressRotated) {
    if (!gzipFile(latestLogPath_, archivePath, outError))
      return false;
    std::filesystem::remove(latestLogPath_, ec);
  } else {
    std::filesystem::rename(latestLogPath_, archivePath, ec);
    if (ec) {
      if (outError)
        *outError = "failed to rotate log file: " + ec.message();
      return false;
    }
  }

  pruneOldArchivesLocked();
  currentLogDate_.clear();
  return true;
}

void ServerLogger::pruneOldArchivesLocked() {
  if (options_.maxFiles == 0 || options_.logDir.empty())
    return;
  std::error_code ec;
  std::vector<std::filesystem::path> archives;
  for (const auto &entry :
       std::filesystem::directory_iterator(options_.logDir, ec)) {
    if (!entry.is_regular_file(ec))
      continue;
    const std::string name = entry.path().filename().string();
    if (isRotatedArchiveName(name))
      archives.push_back(entry.path());
  }
  if (archives.size() <= options_.maxFiles)
    return;
  std::sort(archives.begin(), archives.end(),
            [](const std::filesystem::path &a, const std::filesystem::path &b) {
              return a.filename().string() < b.filename().string();
            });
  const std::size_t toRemove = archives.size() - options_.maxFiles;
  for (std::size_t i = 0; i < toRemove; ++i) {
    std::filesystem::remove(archives[i], ec);
  }
}

void ServerLogger::flush() {
  if (options_.async) {
    std::unique_lock<std::mutex> lock(mutex_);
    queueCv_.wait(lock, [this] { return queue_.empty(); });
    if (logStream_.is_open())
      logStream_.flush();
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (logStream_.is_open())
    logStream_.flush();
}

bool ServerLogger::rotateNow(std::string *outError) {
  flush();
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string today = formatDateYmd(options_.nowFn());
  const std::string dateToUse =
      currentLogDate_.empty() ? today : currentLogDate_;
  if (!rotateCurrentFileLocked(dateToUse, outError))
    return false;
  ensureFileOpenedLocked(today);
  return true;
}

void ServerLogger::workerLoop() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    queueCv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
    while (!queue_.empty()) {
      PendingRecord rec = std::move(queue_.front());
      queue_.pop_front();
      emitRecord(rec);
    }
    queueCv_.notify_all();
    if (stopping_)
      break;
  }
}

// ---------------------------------------------------------------------------
// LangTranslator
// ---------------------------------------------------------------------------

LangTranslator::LangTranslator() { registerBuiltins(); }

void LangTranslator::registerBuiltins() {
  static constexpr std::pair<const char *, const char *> kBuiltins[] = {
      // /tick
      {"commands.tick.query.percentiles",
       "Percentiles: P50: %sms P95: %sms P99: %sms. Sample: %s"},
      {"commands.tick.query.rate.running",
       "Target tick rate: %s per second.\nAverage time per tick: %sms "
       "(Target: %sms)"},
      {"commands.tick.query.rate.sprinting",
       "Target tick rate: %s per second (ignored, reference only).\nAverage "
       "time per tick: %sms"},
      {"commands.tick.rate.success",
       "Set the target tick rate to %s per second"},
      {"commands.tick.sprint.report",
       "Sprint completed with %s ticks per second, or %s ms per tick"},
      {"commands.tick.sprint.stop.fail", "No tick sprint in progress"},
      {"commands.tick.sprint.stop.success",
       "Interrupted the current tick sprint"},
      {"commands.tick.status.frozen", "The game is frozen"},
      {"commands.tick.status.lagging",
       "The game is running, but can't keep up with the target tick rate"},
      {"commands.tick.status.running", "The game is running normally"},
      {"commands.tick.status.sprinting", "The game is sprinting"},
      {"commands.tick.step.fail",
       "Unable to step the game - the game must be frozen first"},
      {"commands.tick.step.stop.fail", "No tick step in progress"},
      {"commands.tick.step.stop.success", "Interrupted the current tick step"},
      {"commands.tick.step.success", "Stepping %s tick(s)"},

      // /time
      {"commands.time.pause", "Paused clock %s"},
      {"commands.time.query.absolute", "Clock %s is at %s tick(s)"},
      {"commands.time.query.day", "Day is %s"},
      {"commands.time.query.daytime", "The time is %s"},
      {"commands.time.query.gametime", "The game time is %s tick(s)"},
      {"commands.time.query.timeline", "Timeline %s is at %s tick(s)"},
      {"commands.time.query.timeline.repetitions",
       "Timeline %s has passed %s repetition(s)"},
      {"commands.time.rate", "Clock %s will now advance at %sx normal rate"},
      {"commands.time.resume", "Resumed clock %s"},
      {"commands.time.set.absolute", "Set %s to %s tick(s)"},
      {"commands.time.set.time_marker", "Set %s to time marker %s"},
      {"commands.time.no_time_marker_found",
       "Time marker %s does not exist for clock %s"},
      {"commands.time.wrong_timeline_for_clock",
       "Timeline %s is not valid for clock %s"},

      // /op & /deop
      {"commands.op.success", "Made %s a server operator"},
      {"commands.op.failed",
       "Nothing changed. The player already is an operator"},
      {"commands.deop.success", "Made %s no longer a server operator"},
      {"commands.deop.failed",
       "Nothing changed. The player is not an operator"},

      // /whitelist
      {"commands.whitelist.enabled", "Whitelist is now turned on"},
      {"commands.whitelist.alreadyOn", "Whitelist is already turned on"},
      {"commands.whitelist.disabled", "Whitelist is now turned off"},
      {"commands.whitelist.alreadyOff", "Whitelist is already turned off"},
      {"commands.whitelist.list",
       "There are %s (out of %s seen) whitelisted player(s): %s"},
      {"commands.whitelist.none", "There are no whitelisted players"},
      {"commands.whitelist.reloaded", "Reloaded the whitelist"},
      {"commands.whitelist.add.success", "Added %s to the whitelist"},
      {"commands.whitelist.add.failed", "Player is already whitelisted"},
      {"commands.whitelist.remove.success", "Removed %s from the whitelist"},
      {"commands.whitelist.remove.failed", "Player is not whitelisted"},

      // /ban, /ban-ip, /banlist, /pardon, /pardon-ip
      {"commands.ban.success", "Banned %s: %s"},
      {"commands.ban.failed", "Nothing changed. The player is already banned"},
      {"commands.banip.success", "Banned IP %s: %s"},
      {"commands.banip.failed",
       "Nothing changed. The IP is already banned"},
      {"commands.banip.invalid", "Invalid IP address or unknown player"},
      {"commands.banlist.list", "There are %s ban(s):"},
      {"commands.banlist.none", "There are no bans"},
      {"commands.pardon.success", "Unbanned %s"},
      {"commands.pardon.failed",
       "Nothing changed. The player is not banned"},
      {"commands.pardonip.success", "Unbanned IP %s"},
      {"commands.pardonip.failed", "Nothing changed. The IP is not banned"},
      {"commands.pardonip.invalid", "Invalid IP address"},

      // /kick
      {"commands.kick.success", "Kicked %s: %s"},
      {"commands.kick.player.notFound", "No player was found"},

      // /save-*
      {"commands.save.saving", "Saving the game (this may take a moment!)"},
      {"commands.save.success", "Saved the game"},
      {"commands.save.alreadyOff", "Saving is already turned off"},
      {"commands.save.disabled", "Automatic saving is now disabled"},
      {"commands.save.alreadyOn", "Saving is already turned on"},
      {"commands.save.enabled", "Automatic saving is now enabled"},
      {"commands.save.failed", "Could not save the game (no worlds loaded?)"},

      // /stop
      {"commands.stop.stopping", "Stopping the server"},

      // /gamerule
      {"commands.gamerule.query", "Game rule %s is currently set to: %s"},
      {"commands.gamerule.set", "Game rule %s has been set to: %s"},

      // /tuff
      {"commands.tuff.status",
       "TuffMC Status: TPS %s | MSPT %s ms | Chunks %s | Entities %s"},
      {"commands.tuff.config.entry", "%s = %s  (%s)"},
      {"commands.tuff.config.not_found", "Unknown config key: %s"},
      {"commands.tuff.compat.summary", "World compat: %s"},
  };
  for (const auto &[k, v] : kBuiltins)
    table_.emplace(k, v);
}

bool LangTranslator::loadFromJsonFile(const std::filesystem::path &enUsJsonPath,
                                      std::string *outError) {
  std::ifstream in(enUsJsonPath, std::ios::binary);
  if (!in) {
    if (outError)
      *outError = "cannot open lang file: " + enUsJsonPath.string();
    return false;
  }
  std::ostringstream buf;
  buf << in.rdbuf();
  return loadFromJsonString(buf.str(), outError);
}

bool LangTranslator::loadFromJsonString(std::string_view jsonText,
                                        std::string *outError) {
  picojson::value root;
  std::string err;
  (void)picojson::parse(root, jsonText.data(), jsonText.data() + jsonText.size(),
                        &err);
  if (!err.empty()) {
    if (outError)
      *outError = "invalid lang JSON: " + err;
    return false;
  }
  if (!root.is<picojson::object>()) {
    if (outError)
      *outError = "expected JSON object at root of lang file";
    return false;
  }
  const auto &obj = root.get<picojson::object>();
  for (const auto &[key, val] : obj) {
    if (val.is<std::string>())
      table_[key] = val.get<std::string>();
  }
  return true;
}

std::optional<std::string_view>
LangTranslator::findTemplate(std::string_view key) const noexcept {
  const auto it = table_.find(std::string(key));
  if (it == table_.end())
    return std::nullopt;
  return std::string_view(it->second);
}

std::string
LangTranslator::formatTemplate(std::string_view pattern,
                               const std::vector<std::string> &args) {
  std::string out;
  out.reserve(pattern.size() + args.size() * 8);
  std::size_t seqIndex = 0;

  for (std::size_t i = 0; i < pattern.size();) {
    if (pattern[i] != '%') {
      out.push_back(pattern[i]);
      ++i;
      continue;
    }
    if (i + 1 >= pattern.size()) {
      out.push_back('%');
      break;
    }
    if (pattern[i + 1] == '%') {
      out.push_back('%');
      i += 2;
      continue;
    }
    if (pattern[i + 1] == 's') {
      if (seqIndex < args.size()) {
        out.append(args[seqIndex]);
      } else {
        out.append("%s");
      }
      ++seqIndex;
      i += 2;
      continue;
    }
    // Check positional %N$s (1-based index).
    std::size_t j = i + 1;
    while (j < pattern.size() &&
           std::isdigit(static_cast<unsigned char>(pattern[j]))) {
      ++j;
    }
    if (j > i + 1 && j + 1 < pattern.size() && pattern[j] == '$' &&
        pattern[j + 1] == 's') {
      std::size_t oneBased = 0;
      bool overflow = false;
      for (std::size_t k = i + 1; k < j; ++k) {
        const std::size_t digit = static_cast<std::size_t>(pattern[k] - '0');
        if (oneBased > (std::size_t(-1) - digit) / 10) {
          overflow = true;
          break;
        }
        oneBased = oneBased * 10 + digit;
      }
      if (!overflow && oneBased >= 1 && (oneBased - 1) < args.size()) {
        out.append(args[oneBased - 1]);
      } else {
        out.append(pattern.substr(i, (j + 2) - i));
      }
      i = j + 2;
      continue;
    }

    out.push_back('%');
    ++i;
  }
  return out;
}

std::string LangTranslator::translate(std::string_view key,
                                      const std::vector<std::string> &args) const {
  if (const auto tmpl = findTemplate(key))
    return formatTemplate(*tmpl, args);
  return formatTemplate(key, args);
}

} // namespace tuff::server
