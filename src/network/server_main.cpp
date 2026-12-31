#include "tuff/world/entity/entity_section_manager.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/player_rules.hpp"
#endif
#include "tuff/world/item/item.hpp"
#include "inbound.hpp"
#include "tuff/world/entity/decoration/armor_stand.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/vehicles.hpp"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "parallel_hashmap/phmap.h"
#include "tuff/commands/builtin_commands.hpp"
#include "tuff/commands/command.hpp"
#include "tuff/world/level/datapack_state.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/chunk/litematic.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/core/allocator.hpp"
#include "tuff/core/asset_locator.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/tick_pacing.hpp"
#include "tuff/network/outbox.hpp"
#include "tuff/network/player_list_store.hpp"
#include "tuff/network/progression_sync.hpp"
#include "tuff/network/protocol_sync.hpp"
#include "tuff/network/server_properties.hpp"
#include "tuff/network/session_progression.hpp"
#include "tuff/network/tick_timing.hpp"
#include "tuff/server/cli/dialect.hpp"
#include "tuff/server/compiled_mods.hpp"
#include "tuff/server/config/effective_config.hpp"
#include "tuff/server/config/toml_lite.hpp"
#include "tuff/server/console_input.hpp"
#ifdef TUFF_CARPET
#include "mods/carpet/rules.hpp"
#include "mods/carpet/monitor.hpp"
#include "mods/carpet/player_persistence.hpp"
#endif
#include "tuff/server/eula.hpp"
#include "tuff/server/logging.hpp"
#include "tuff/server/session_lock.hpp"
#include "tuff/server/shutdown.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/storage/world_compat.hpp"
#include "tuff/world/storage/world_layout.hpp"
#include "tuff/world/storage/world_upgrader.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/level/portal.hpp"
#include "tuff/world/level/server_worlds.hpp"
#include "tuff/world/chunk/storage.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/level/world_chunk_manager.hpp"
#include "tuff/world/levelgen/chunk_generator.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <tuple>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>
#include "tuff/world/level/world_observers.hpp"

using namespace tuff;
using namespace tuff::net;

namespace tuff::detail {
void setSafeModeWorldOpen(bool enabled) noexcept;
} // namespace tuff::detail

namespace {
class ScopedSafeModeWorldOpen {
public:
  explicit ScopedSafeModeWorldOpen(bool enabled) noexcept : enabled_(enabled) {
    if (enabled_)
      tuff::detail::setSafeModeWorldOpen(true);
  }
  ~ScopedSafeModeWorldOpen() noexcept {
    if (enabled_)
      tuff::detail::setSafeModeWorldOpen(false);
  }
  ScopedSafeModeWorldOpen(const ScopedSafeModeWorldOpen &) = delete;
  ScopedSafeModeWorldOpen &operator=(const ScopedSafeModeWorldOpen &) = delete;

private:
  bool enabled_ = false;
};

bool isEligibleWorldDataPackPath(const std::filesystem::path &entryPath) {
  std::error_code ec;
  if (!std::filesystem::is_directory(entryPath, ec) || ec)
    return false;
  const bool hasMeta =
      std::filesystem::is_regular_file(entryPath / "pack.mcmeta", ec) && !ec;
  ec.clear();
  const bool hasData =
      std::filesystem::is_directory(entryPath / "data", ec) && !ec;
  return hasMeta || hasData;
}

std::optional<bool> readLevelHardcoreFlag(const nbt::RootTag &root) {
  const nbt::Tag *dataTag = root.value.get("Data");
  if (!dataTag || !dataTag->isCompound())
    return std::nullopt;
  if (const nbt::Tag *ds = dataTag->get("difficulty_settings");
      ds && ds->isCompound()) {
    if (const nbt::Tag *hc = ds->get("hardcore"); hc && hc->isInteger())
      return hc->asNumber() != 0;
  }
  if (const nbt::Tag *hc = dataTag->get("hardcore"); hc && hc->isInteger())
    return hc->asNumber() != 0;
  return std::nullopt;
}

void writeDataPacksToLevelRoot(nbt::RootTag &levelRoot,
                               const std::vector<std::string> &enabled,
                               const std::vector<std::string> &disabled) {
  nbt::Tag *dataTag = levelRoot.value.get("Data");
  if (!dataTag || !dataTag->isCompound())
    return;
  nbt::Tag dp = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> enabledList;
  enabledList.reserve(enabled.size());
  for (const std::string &id : enabled)
    enabledList.push_back(nbt::Tag::makeString(id));
  std::vector<nbt::Tag> disabledList;
  disabledList.reserve(disabled.size());
  for (const std::string &id : disabled) {
    if (std::find(enabled.begin(), enabled.end(), id) == enabled.end())
      disabledList.push_back(nbt::Tag::makeString(id));
  }
  dp.put("Enabled", nbt::Tag::makeList(8, std::move(enabledList)));
  dp.put("Disabled", nbt::Tag::makeList(8, std::move(disabledList)));
  dataTag->put("DataPacks", std::move(dp));
}

void applyNewWorldPropertiesToLevelDat(const std::filesystem::path &worldDir,
                                       const ServerProperties &props) {
  WorldMetadata meta = loadWorldMetadata(worldDir, false);
  setWorldMetadataDifficulty(meta, props.difficulty);
  if (nbt::Tag *dataTag = meta.levelRoot.value.get("Data");
      dataTag && dataTag->isCompound()) {
    // Persist both 26.1 difficulty_settings.hardcore and Data.hardcore.
    nbt::Tag ds = nbt::Tag::makeCompound();
    if (const nbt::Tag *existing = dataTag->get("difficulty_settings");
        existing && existing->isCompound()) {
      ds = *existing;
    }
    ds.put("hardcore", nbt::Tag::makeByte(props.hardcore ? 1 : 0));
    if (!ds.get("locked"))
      ds.put("locked", nbt::Tag::makeByte(0));
    dataTag->put("difficulty_settings", std::move(ds));
    dataTag->put("hardcore", nbt::Tag::makeByte(props.hardcore ? 1 : 0));
  }
  std::vector<std::string> initialEnabled;
  for (const std::string &id : props.parsedInitialEnabledPacks()) {
    if (std::find(initialEnabled.begin(), initialEnabled.end(), id) ==
        initialEnabled.end()) {
      initialEnabled.push_back(id);
    }
  }
  if (initialEnabled.empty())
    initialEnabled.push_back("vanilla");
  std::vector<std::string> initialDisabled;
  for (const std::string &id : props.parsedInitialDisabledPacks()) {
    if (std::find(initialEnabled.begin(), initialEnabled.end(), id) ==
            initialEnabled.end() &&
        std::find(initialDisabled.begin(), initialDisabled.end(), id) ==
            initialDisabled.end()) {
      initialDisabled.push_back(id);
    }
  }
  writeDataPacksToLevelRoot(meta.levelRoot, initialEnabled, initialDisabled);
  saveWorldMetadata(worldDir, meta);
}

volatile std::sig_atomic_t stopRequested = 0;
void stop(int) { stopRequested = 1; }

// 命令方块执行器（对应 ServerLevel.getServer().getCommands()）。
// World 只持有无状态函数指针，绑定寿命严格由 ScopedCommandBlockBinding 与
// NetworkTeardownGuard 共同托管，避免悬空全局裸指针。
struct CommandBlockRuntimeBinding {
  const command::Dispatcher *dispatcher = nullptr;
  command::Context *context = nullptr;
  bool enabled = true;
};

CommandBlockRuntimeBinding &commandBlockBindingStorage() noexcept {
  thread_local CommandBlockRuntimeBinding binding;
  return binding;
}

class ScopedCommandBlockBinding {
public:
  ScopedCommandBlockBinding(const command::Dispatcher &dispatcher,
                            command::Context &context,
                            bool enabled = true) noexcept
      : previous_(commandBlockBindingStorage()) {
    commandBlockBindingStorage() = {&dispatcher, &context, enabled};
  }
  ~ScopedCommandBlockBinding() { clear(); }
  ScopedCommandBlockBinding(const ScopedCommandBlockBinding &) = delete;
  ScopedCommandBlockBinding &
  operator=(const ScopedCommandBlockBinding &) = delete;
  void clear() noexcept {
    if (active_) {
      commandBlockBindingStorage() = previous_;
      active_ = false;
    }
  }

private:
  CommandBlockRuntimeBinding previous_;
  bool active_ = true;
};

bool executeCommandBlockCommand(World &world, Vec3 position, float yaw,
                                std::string_view line, int permissionLevel,
                                CommandBlockExecution &out) {
  const auto binding = commandBlockBindingStorage();
  if (!binding.enabled || !binding.dispatcher || !binding.context)
    return false;
  command::Source source;
  source.permissionLevel = permissionLevel;
  source.name = "@";
  source.world = &world;
  source.position = position;
  source.yaw = yaw;
  source.pitch = 0.0f;
  // BaseCommandBlock.performCommand (BaseCommandBlock.java:107-111):
  // SuccessCount counts successful result callbacks, not the command's raw int
  // return value (e.g., `time query time` at tick 0 or 6000 yields 1).
  int successfulCallbacks = 0;
  bool callbackInvoked = false;
  source.resultCallback = [&successfulCallbacks, &callbackInvoked](bool success,
                                                                   int) {
    callbackInvoked = true;
    if (success)
      ++successfulCallbacks;
  };
  command::Context context = *binding.context;
  context.world = &world;
  // BaseCommandBlock.performCommand 走 performPrefixedCommand，允许命令文本带
  // 前导斜杠；Dispatcher 只接受不带斜杠的行。
  const std::string_view body =
      !line.empty() && line.front() == '/' ? line.substr(1) : line;
  const int result = binding.dispatcher->run(body, source, context);
  if (!callbackInvoked && result < 0)
    return false;
  out.successCount = successfulCallbacks;
  // 对应 CloseableCommandBlockSource.sendSystemMessage：最后一条反馈写入 LastOutput。
  for (const auto &message : source.messages) {
    std::string text = message.key;
    for (const auto &arg : message.args) {
      text += ' ';
      text += arg;
    }
    out.lastOutput = std::move(text);
    out.hasLastOutput = true;
  }
  return true;
}

// English strings for the keys /tick emits, copied from the 26.1.2 client's
// assets/minecraft/lang/en_us.json. A connected client resolves the same keys
// itself; this table is only for the server console, which has no language
// files.
const char *consoleText(std::string_view key) {
  static const phmap::flat_hash_map<std::string_view, const char *> table{
      {"commands.tick.query.percentiles",
       "Percentiles: P50: %sms P95: %sms P99: %sms. Sample: %s"},
      {"commands.tick.query.rate.running",
       "Target tick rate: %s per second.\nAverage time per tick: %sms "
       "(Target: %sms)"},
      {"commands.tick.query.rate.sprinting",
       "Target tick rate: %s per second (ignored, reference only).\nAverage "
       "time per tick: %sms"},
      {"commands.tick.rate.success", "Set the target tick rate to %s per second"},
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
      {"commands.tick.step.stop.success",
       "Interrupted the current tick step"},
      {"commands.tick.step.success", "Stepping %s tick(s)"},
      {"commands.time.pause", "Paused clock %s"},
      {"commands.time.query.absolute", "Clock %s is at %s tick(s)"},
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
      {"commands.op.success", "Made %s a server operator"},
      {"commands.op.failed", "Nothing changed. The player already is an operator"},
      {"commands.deop.success", "Made %s no longer a server operator"},
      {"commands.deop.failed", "Nothing changed. The player is not an operator"},
      {"commands.whitelist.enabled", "Whitelist is now turned on"},
      {"commands.whitelist.alreadyOn", "Whitelist is already turned on"},
      {"commands.whitelist.disabled", "Whitelist is now turned off"},
      {"commands.whitelist.alreadyOff", "Whitelist is already turned off"},
      {"commands.whitelist.list", "There are %s (out of %s seen) whitelisted player(s): %s"},
      {"commands.whitelist.none", "There are no whitelisted players"},
      {"commands.whitelist.reloaded", "Reloaded the whitelist"},
      {"commands.whitelist.add.success", "Added %s to the whitelist"},
      {"commands.whitelist.add.failed", "Player is already whitelisted"},
      {"commands.whitelist.remove.success", "Removed %s from the whitelist"},
      {"commands.whitelist.remove.failed", "Player is not whitelisted"},
      {"commands.ban.success", "Banned %s: %s"},
      {"commands.ban.failed", "Nothing changed. The player is already banned"},
      {"commands.banip.success", "Banned IP %s: %s"},
      {"commands.banip.failed", "Nothing changed. The IP is already banned"},
      {"commands.banip.invalid", "Invalid IP address or unknown player"},
      {"commands.banlist.list", "There are %s ban(s):"},
      {"commands.banlist.none", "There are no bans"},
      {"commands.pardon.success", "Unbanned %s"},
      {"commands.pardon.failed", "Nothing changed. The player is not banned"},
      {"commands.pardonip.success", "Unbanned IP %s"},
      {"commands.pardonip.failed", "Nothing changed. The IP is not banned"},
      {"commands.pardonip.invalid", "Invalid IP address"},
      {"commands.kick.success", "Kicked %s: %s"},
      {"commands.kick.player.notFound", "No player was found"},
      {"commands.save.saving", "Saving the game (this may take a moment!)"},
      {"commands.save.success", "Saved the game"},
      {"commands.save.alreadyOff", "Saving is already turned off"},
      {"commands.save.disabled", "Automatic saving is now disabled"},
      {"commands.save.alreadyOn", "Saving is already turned on"},
      {"commands.save.enabled", "Automatic saving is now enabled"},
      {"commands.stop.stopping", "Stopping the server"},
      {"argument.player.unknown", "That player does not exist"},
      {"argument.entity.notfound.player", "No player was found"},
      {"argument.player.entities",
       "Only players may be affected by this command, but the provided selector includes entities"},
  };
  const auto it = table.find(key);
  return it == table.end() ? nullptr : it->second;
}
// Component.translatable rendering for the console: substitute the arguments for
// "%s" in order, like the client's formatter does.
std::string formatConsole(const command::Message &message) {
  const char *format = consoleText(message.key);
  if (!format)
    return message.key + (message.args.empty() ? "" : " " + message.args.front());
  std::string out = format;
  for (const auto &argument : message.args) {
    const auto at = out.find("%s");
    if (at == std::string::npos)
      break;
    out.replace(at, 2, argument);
  }
  return out;
}

// Reads complete lines off the server stdin. The reader runs on its own thread
// so a blocking read never stalls the tick loop; the loop drains the queue.
// On both POSIX and Windows, stop() cancels/wakes the reader immediately so
// shutdown never hangs waiting for stdin and always releases session.lock.
class ConsoleInput {
public:
  explicit ConsoleInput(bool enabled = true) {
    if (!enabled)
      return;
#ifndef _WIN32
    if (::pipe(wakePipe_) != 0)
      wakePipe_[0] = wakePipe_[1] = -1;
#else
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#endif
    worker_ = std::thread([this] { run(); });
  }
  ~ConsoleInput() { stop(); }

  ConsoleInput(const ConsoleInput &) = delete;
  ConsoleInput &operator=(const ConsoleInput &) = delete;

  void stop() noexcept {
    done_.store(true, std::memory_order_release);
#ifndef _WIN32
    if (wakePipe_[1] >= 0) {
      const char wake = 1;
      while (::write(wakePipe_[1], &wake, 1) < 0 && errno == EINTR) {
      }
    }
#else
    if (stopEvent_ != nullptr) {
      (void)SetEvent(stopEvent_);
    }
    {
      std::lock_guard<std::mutex> lock(winThreadMutex_);
      if (workerThreadHandle_ != nullptr) {
        (void)CancelSynchronousIo(workerThreadHandle_);
      }
    }
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn != INVALID_HANDLE_VALUE && hIn != nullptr) {
      DWORD mode = 0;
      if (GetConsoleMode(hIn, &mode)) {
        INPUT_RECORD rec{};
        rec.EventType = FOCUS_EVENT;
        DWORD written = 0;
        (void)WriteConsoleInputW(hIn, &rec, 1, &written);
      } else {
        (void)CancelIoEx(hIn, nullptr);
      }
    }
#endif
    if (worker_.joinable())
      worker_.join();
#ifndef _WIN32
    if (wakePipe_[0] >= 0) {
      ::close(wakePipe_[0]);
      wakePipe_[0] = -1;
    }
    if (wakePipe_[1] >= 0) {
      ::close(wakePipe_[1]);
      wakePipe_[1] = -1;
    }
#else
    if (stopEvent_ != nullptr) {
      (void)CloseHandle(stopEvent_);
      stopEvent_ = nullptr;
    }
#endif
  }

  // Returns false when no complete line is pending.
  bool next(std::string &line) {
    std::lock_guard lock(mutex_);
    if (pending_.empty())
      return false;
    line = std::move(pending_.front());
    pending_.pop_front();
    return true;
  }

private:
  void pushLine(std::string &buffer) {
    if (buffer.empty())
      return;
    {
      std::lock_guard lock(mutex_);
      pending_.push_back(std::move(buffer));
    }
    buffer.clear();
  }
  void run() {
    std::string buffer;
#ifndef _WIN32
    while (!done_.load(std::memory_order_acquire)) {
      struct pollfd fds[2]{
          {STDIN_FILENO, POLLIN, 0},
          {wakePipe_[0], POLLIN, 0},
      };
      const nfds_t nfds = wakePipe_[0] >= 0 ? 2 : 1;
      const int timeoutMs = wakePipe_[0] >= 0 ? -1 : 25;
      const int ready = ::poll(fds, nfds, timeoutMs);
      if (ready < 0) {
        if (errno == EINTR)
          continue;
        break;
      }
      if (ready == 0)
        continue;
      if (done_.load(std::memory_order_acquire) ||
          (nfds == 2 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))) {
        break;
      }
      if (fds[0].revents & (POLLIN | POLLHUP)) {
        char ch = 0;
        const ssize_t n = ::read(STDIN_FILENO, &ch, 1);
        if (n == 0)
          break;
        if (n < 0) {
          if (errno == EINTR)
            continue;
          break;
        }
        if (ch != '\n' && ch != '\r') {
          buffer.push_back(ch);
          continue;
        }
        pushLine(buffer);
        continue;
      }
      if (fds[0].revents & (POLLERR | POLLNVAL))
        break;
    }
    pushLine(buffer);
#else
    HANDLE dupThread = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                        GetCurrentProcess(), &dupThread, 0, FALSE,
                        DUPLICATE_SAME_ACCESS)) {
      std::lock_guard<std::mutex> lock(winThreadMutex_);
      workerThreadHandle_ = dupThread;
    }
    struct WinThreadHandleGuard {
      std::mutex &mtx;
      HANDLE &slot;
      ~WinThreadHandleGuard() {
        HANDLE h = nullptr;
        {
          std::lock_guard<std::mutex> lock(mtx);
          h = slot;
          slot = nullptr;
        }
        if (h != nullptr)
          (void)CloseHandle(h);
      }
    } threadHandleGuard{winThreadMutex_, workerThreadHandle_};

    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn == INVALID_HANDLE_VALUE || hIn == nullptr)
      return;

    DWORD consoleMode = 0;
    if (GetConsoleMode(hIn, &consoleMode)) {
      while (!done_.load(std::memory_order_acquire)) {
        if (stopEvent_ != nullptr) {
          HANDLE waits[2]{stopEvent_, hIn};
          const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
          if (w == WAIT_OBJECT_0 || w == WAIT_FAILED ||
              done_.load(std::memory_order_acquire)) {
            break;
          }
          if (w != WAIT_OBJECT_0 + 1)
            continue;
        } else {
          const DWORD w = WaitForSingleObject(hIn, 25);
          if (w == WAIT_TIMEOUT)
            continue;
          if (w != WAIT_OBJECT_0 || done_.load(std::memory_order_acquire))
            break;
        }
        DWORD avail = 0;
        if (!GetNumberOfConsoleInputEvents(hIn, &avail) || avail == 0)
          continue;
        INPUT_RECORD rec{};
        DWORD readCount = 0;
        if (!ReadConsoleInputW(hIn, &rec, 1, &readCount) || readCount == 0)
          break;
        if (done_.load(std::memory_order_acquire))
          break;
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown)
          continue;
        const KEY_EVENT_RECORD &ke = rec.Event.KeyEvent;
        if (ke.wVirtualKeyCode == VK_RETURN) {
          std::fwrite("\n", 1, 1, stdout);
          std::fflush(stdout);
          pushLine(buffer);
          continue;
        }
        if (ke.wVirtualKeyCode == VK_BACK) {
          if (!buffer.empty()) {
            std::size_t pos = buffer.size() - 1;
            while (pos > 0 &&
                   (static_cast<unsigned char>(buffer[pos]) & 0xC0) == 0x80) {
              --pos;
            }
            buffer.erase(pos);
            std::fwrite("\b \b", 1, 3, stdout);
            std::fflush(stdout);
          }
          continue;
        }
        if (ke.uChar.UnicodeChar >= 0x20) {
          char utf8Buf[8]{};
          const int n = WideCharToMultiByte(CP_UTF8, 0, &ke.uChar.UnicodeChar,
                                            1, utf8Buf, sizeof(utf8Buf),
                                            nullptr, nullptr);
          if (n > 0) {
            buffer.append(utf8Buf, static_cast<std::size_t>(n));
            std::fwrite(utf8Buf, 1, static_cast<std::size_t>(n), stdout);
            std::fflush(stdout);
          }
        }
      }
      pushLine(buffer);
      return;
    }

    const DWORD fileType = GetFileType(hIn);
    if (fileType == FILE_TYPE_PIPE) {
      char chunk[256];
      while (!done_.load(std::memory_order_acquire)) {
        DWORD avail = 0;
        if (!PeekNamedPipe(hIn, nullptr, 0, nullptr, &avail, nullptr))
          break;
        if (avail == 0) {
          if (stopEvent_ != nullptr) {
            if (WaitForSingleObject(stopEvent_, 20) == WAIT_OBJECT_0)
              break;
          } else {
            Sleep(20);
          }
          continue;
        }
        const DWORD toRead =
            std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
        DWORD got = 0;
        if (!ReadFile(hIn, chunk, toRead, &got, nullptr) || got == 0)
          break;
        for (DWORD i = 0; i < got; ++i) {
          const char ch = chunk[i];
          if (ch != '\n' && ch != '\r')
            buffer.push_back(ch);
          else
            pushLine(buffer);
        }
      }
      pushLine(buffer);
      return;
    }

    char chunk[256];
    while (!done_.load(std::memory_order_acquire)) {
      if (stopEvent_ != nullptr &&
          WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) {
        break;
      }
      DWORD got = 0;
      if (!ReadFile(hIn, chunk, sizeof(chunk), &got, nullptr) || got == 0)
        break;
      for (DWORD i = 0; i < got; ++i) {
        const char ch = chunk[i];
        if (ch != '\n' && ch != '\r')
          buffer.push_back(ch);
        else
          pushLine(buffer);
      }
    }
    pushLine(buffer);
#endif
    // stdin hit EOF (a piped script or a closed console): the server keeps
    // running instead of treating it as a stop request.
  }
  std::mutex mutex_;
  std::deque<std::string> pending_;
  std::atomic<bool> done_{false};
#ifndef _WIN32
  int wakePipe_[2]{-1, -1};
#else
  HANDLE stopEvent_ = nullptr;
  std::mutex winThreadMutex_;
  HANDLE workerThreadHandle_ = nullptr;
#endif
  std::thread worker_;
};

// Aligns with DedicatedServer.java:324-330 & ServerWatchdog.java:31-74.
// Monitors the main tick loop's last-tick timestamp when maxTickTimeMs > 0;
// if a single tick exceeds maxTickTimeMs while running and not shutting down,
// logs fatal watchdog messages, writes crash-reports/crash-<timestamp>-server.txt,
// and terminates via std::_Exit(1).
class ServerWatchdog {
public:
  ServerWatchdog(std::int64_t maxTickTimeMs, std::filesystem::path serverDir,
                 tuff::server::ServerLogger *logger)
      : maxTickTimeMs_(maxTickTimeMs),
        maxTickTimeNanos_(maxTickTimeMs > 0 ? maxTickTimeMs * 1000000LL : 0),
        serverDir_(std::move(serverDir)),
        logger_(logger),
        mainThreadId_(std::this_thread::get_id()) {}

  ~ServerWatchdog() { stop(); }

  ServerWatchdog(const ServerWatchdog &) = delete;
  ServerWatchdog &operator=(const ServerWatchdog &) = delete;

  void start(std::chrono::steady_clock::time_point initialNextTick) {
    if (maxTickTimeMs_ <= 0)
      return;
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true,
                                          std::memory_order_acq_rel)) {
      return;
    }
    const std::int64_t anchor =
        std::max(toNanos(initialNextTick), nowNanos());
    inSocketWait_.store(false, std::memory_order_relaxed);
    tickStartNanos_.store(anchor, std::memory_order_relaxed);
    nextTickDeadlineNanos_.store(anchor, std::memory_order_relaxed);
    tickEpoch_.store(0, std::memory_order_release);
    thread_ = std::thread([this] { run(); });
  }

  void beginSocketWait() noexcept {
    inSocketWait_.store(true, std::memory_order_release);
  }

  void endSocketWait(std::chrono::steady_clock::time_point nextTickDeadline,
                     int ticksCompleted, int activeConnections,
                     double targetMsPerTick) noexcept {
    const std::int64_t anchor =
        std::max(toNanos(nextTickDeadline), nowNanos());
    nextTickDeadlineNanos_.store(anchor, std::memory_order_release);
    ticksCompleted_.store(ticksCompleted, std::memory_order_relaxed);
    activeConnections_.store(activeConnections, std::memory_order_relaxed);
    targetTickMsX100_.store(
        static_cast<std::int64_t>(std::llround(targetMsPerTick * 100.0)),
        std::memory_order_relaxed);
    inSocketWait_.store(false, std::memory_order_release);
  }

  void beginTick(std::chrono::steady_clock::time_point tickStart,
                 std::chrono::steady_clock::time_point nextTickDeadline,
                 int ticksCompleted, int activeConnections,
                 double targetMsPerTick) noexcept {
    const std::int64_t startNanos = toNanos(tickStart);
    tickStartNanos_.store(startNanos, std::memory_order_relaxed);
    nextTickDeadlineNanos_.store(std::max(toNanos(nextTickDeadline), startNanos),
                                 std::memory_order_relaxed);
    ticksCompleted_.store(ticksCompleted, std::memory_order_relaxed);
    activeConnections_.store(activeConnections, std::memory_order_relaxed);
    targetTickMsX100_.store(
        static_cast<std::int64_t>(std::llround(targetMsPerTick * 100.0)),
        std::memory_order_relaxed);
    inSocketWait_.store(false, std::memory_order_relaxed);
    // Odd epoch marks an active tick in progress.
    const std::uint64_t prev = tickEpoch_.load(std::memory_order_relaxed);
    tickEpoch_.store((prev & ~1ULL) + 1ULL, std::memory_order_release);
  }

  void endTick(std::chrono::steady_clock::time_point nextTickDeadline,
               int ticksCompleted, int activeConnections,
               double targetMsPerTick) noexcept {
    const std::int64_t anchor =
        std::max(toNanos(nextTickDeadline), nowNanos());
    nextTickDeadlineNanos_.store(anchor, std::memory_order_relaxed);
    ticksCompleted_.store(ticksCompleted, std::memory_order_relaxed);
    activeConnections_.store(activeConnections, std::memory_order_relaxed);
    targetTickMsX100_.store(
        static_cast<std::int64_t>(std::llround(targetMsPerTick * 100.0)),
        std::memory_order_relaxed);
    // Even epoch marks idle inter-tick state (no active tick).
    const std::uint64_t prev = tickEpoch_.load(std::memory_order_relaxed);
    tickEpoch_.store((prev + 1ULL) & ~1ULL, std::memory_order_release);
  }

  void stop() noexcept {
    {
      std::lock_guard<std::mutex> lock(cvMutex_);
      if (!running_.exchange(false, std::memory_order_acq_rel))
        return;
    }
    cv_.notify_all();
    if (thread_.joinable())
      thread_.join();
  }

private:
  static std::int64_t
  toNanos(std::chrono::steady_clock::time_point tp) noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               tp.time_since_epoch())
        .count();
  }

  static std::int64_t nowNanos() noexcept {
    return toNanos(std::chrono::steady_clock::now());
  }

  static std::string formatLocalTimestamp(bool forFilename) {
    const std::time_t now = std::time(nullptr);
    std::tm tmLocal{};
#ifdef _WIN32
    localtime_s(&tmLocal, &now);
#else
    localtime_r(&now, &tmLocal);
#endif
    char buf[80]{};
    if (forFilename) {
      std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d_%02d.%02d.%02d",
                    tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
                    tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
    } else {
      std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                    tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
                    tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
    }
    return std::string(buf);
  }

  void logError(const std::string &msg) const {
    if (logger_)
      logger_->error("Server Watchdog", msg);
    std::cerr << "[Server Watchdog/FATAL]: " << msg << std::endl;
  }

  void run() {
    std::unique_lock<std::mutex> lock(cvMutex_);
    while (running_.load(std::memory_order_acquire)) {
      if (stopRequested || tuff::server::isStopRequested())
        return;
      const std::uint64_t epoch1 = tickEpoch_.load(std::memory_order_acquire);
      const bool inTick = (epoch1 & 1ULL) != 0ULL;
      const bool waitingSocket =
          !inTick && inSocketWait_.load(std::memory_order_acquire);
      std::int64_t deltaNanos = 0;
      bool overdue = false;
      if (inTick) {
        const std::int64_t startNanos =
            tickStartNanos_.load(std::memory_order_acquire);
        const std::uint64_t epoch2 = tickEpoch_.load(std::memory_order_acquire);
        if (epoch1 == epoch2) {
          deltaNanos = nowNanos() - startNanos;
          overdue = deltaNanos > maxTickTimeNanos_;
        }
      } else if (!waitingSocket) {
        const std::int64_t deadlineNanos =
            nextTickDeadlineNanos_.load(std::memory_order_acquire);
        const std::uint64_t epoch2 = tickEpoch_.load(std::memory_order_acquire);
        if (epoch1 == epoch2 &&
            !inSocketWait_.load(std::memory_order_acquire)) {
          deltaNanos = nowNanos() - deadlineNanos;
          overdue = deltaNanos > maxTickTimeNanos_;
        }
      }
      if (overdue) {
        // Re-verify state right before terminating to avoid any TOCTOU race
        // across tick completion or entering inter-tick socket wait.
        const std::uint64_t epochConfirm =
            tickEpoch_.load(std::memory_order_acquire);
        if (!running_.load(std::memory_order_acquire) || stopRequested ||
            tuff::server::isStopRequested() || epochConfirm != epoch1 ||
            (!inTick && inSocketWait_.load(std::memory_order_acquire))) {
          continue;
        }
        lock.unlock();
        const double deltaSec = static_cast<double>(deltaNanos) / 1.0e9;
        const double targetSec =
            static_cast<double>(
                targetTickMsX100_.load(std::memory_order_relaxed)) /
            100000.0;
        char deltaBuf[32]{};
        char targetBuf[32]{};
        std::snprintf(deltaBuf, sizeof(deltaBuf), "%.2f", deltaSec);
        std::snprintf(targetBuf, sizeof(targetBuf), "%.2f", targetSec);
        logError(std::string("A single server tick took ") + deltaBuf +
                 " seconds (should be max " + targetBuf + ")");
        logError(
            "Considering it to be crashed, server will forcibly shutdown.");

        const std::filesystem::path baseDir =
            serverDir_.empty() ? std::filesystem::path(".") : serverDir_;
        const std::filesystem::path crashDir = baseDir / "crash-reports";
        const std::filesystem::path crashFile =
            crashDir /
            ("crash-" + formatLocalTimestamp(true) + "-server.txt");
        bool saved = false;
        try {
          std::error_code ec;
          std::filesystem::create_directories(crashDir, ec);
          std::ofstream out(crashFile, std::ios::binary | std::ios::trunc);
          if (out) {
            std::ostringstream tidStream;
            tidStream << mainThreadId_;
            out << "---- Minecraft Crash Report ----\n"
                << "// Watching Server\n\n"
                << "Time: " << formatLocalTimestamp(false) << "\n"
                << "Description: Watching Server\n\n"
                << "A single server tick took " << deltaBuf
                << " seconds (should be max " << targetBuf << ")\n"
                << "Considering it to be crashed, server will forcibly shutdown.\n\n"
                << "-- Watchdog Diagnostics --\n"
                << "Details:\n"
                << "\tMax tick time (ms): " << maxTickTimeMs_ << "\n"
                << "\tObserved stall (s): " << deltaBuf << "\n"
                << "\tTarget tick time (s): " << targetBuf << "\n"
                << "\tTicks completed: "
                << ticksCompleted_.load(std::memory_order_relaxed) << "\n"
                << "\tActive connections: "
                << activeConnections_.load(std::memory_order_relaxed) << "\n"
                << "\tMain thread ID: " << tidStream.str() << "\n"
                << "\tServer version: TuffMC (Minecraft 26.1, protocol 775, DataVersion 4786)\n";
            out.flush();
            saved = static_cast<bool>(out);
          }
        } catch (...) {
          saved = false;
        }
        if (saved) {
          std::error_code ec;
          const auto absPath = std::filesystem::absolute(crashFile, ec);
          logError("This crash report has been saved to: " +
                   (ec ? crashFile.string() : absPath.string()));
        } else {
          logError("We were unable to save this crash report to disk.");
        }
        if (logger_)
          logger_->flush();
        std::cerr.flush();
        std::cout.flush();
        std::_Exit(1);
      }
      const std::int64_t remainingNanos =
          waitingSocket
              ? maxTickTimeNanos_
              : std::max<std::int64_t>(
                    1000000LL,
                    maxTickTimeNanos_ - std::max<std::int64_t>(0, deltaNanos));
      const auto sleepMs = std::chrono::milliseconds(
          std::clamp<std::int64_t>(remainingNanos / 1000000LL, 1, 1000));
      cv_.wait_for(lock, sleepMs, [this] {
        return !running_.load(std::memory_order_acquire) || stopRequested ||
               tuff::server::isStopRequested();
      });
    }
  }

  std::int64_t maxTickTimeMs_ = 0;
  std::int64_t maxTickTimeNanos_ = 0;
  std::filesystem::path serverDir_;
  tuff::server::ServerLogger *logger_ = nullptr;
  std::thread::id mainThreadId_;
  std::atomic<bool> running_{false};
  std::atomic<bool> inSocketWait_{false};
  std::atomic<std::uint64_t> tickEpoch_{0};
  std::atomic<std::int64_t> tickStartNanos_{0};
  std::atomic<std::int64_t> nextTickDeadlineNanos_{0};
  std::atomic<int> ticksCompleted_{0};
  std::atomic<int> activeConnections_{0};
  std::atomic<std::int64_t> targetTickMsX100_{5000};
  std::mutex cvMutex_;
  std::condition_variable cv_;
  std::thread thread_;
};


#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle invalidSocket = INVALID_SOCKET;
void closeSocket(SocketHandle s) { closesocket(s); }
bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
void nonblocking(SocketHandle s) {
  u_long one = 1;
  if (ioctlsocket(s, FIONBIO, &one))
    throw ProtocolError("nonblocking socket failed");
}
void setTcpNoDelay(SocketHandle s) {
  int one = 1;
  (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY,
                   reinterpret_cast<const char *>(&one), sizeof(one));
}
struct SocketSystem {
  SocketSystem() {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data))
      throw ProtocolError("WSAStartup failed");
  }
  ~SocketSystem() { WSACleanup(); }
};
#else
using SocketHandle = int;
constexpr SocketHandle invalidSocket = -1;
void closeSocket(SocketHandle s) { close(s); }
bool wouldBlock() {
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
void nonblocking(SocketHandle s) {
  if (fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) == -1)
    throw ProtocolError("nonblocking socket failed");
}
void setTcpNoDelay(SocketHandle s) {
  int one = 1;
  (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}
struct SocketSystem {};
#endif
class Socket {
public:
  explicit Socket(SocketHandle value = invalidSocket) : handle_(value) {}
  ~Socket() {
    if (handle_ != invalidSocket)
      closeSocket(handle_);
  }
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;
  Socket(Socket &&other) noexcept
      : handle_(std::exchange(other.handle_, invalidSocket)) {}
  SocketHandle get() const { return handle_; }

private:
  SocketHandle handle_;
};
// The reader never owns a Session. Only the main thread consumes the mailbox
// and acknowledges changes to the receive codec. EOF/errors follow good packets.
struct ReceiveBatch {
  std::vector<InboundPacket> packets;
  std::size_t bytes = 0;
  enum End { Open, PeerClosed, Invalid } end = Open;
};

struct ReceiveMailbox {
  std::mutex mutex;
  std::deque<ReceiveBatch> queue;
  std::size_t bytes = 0;
  std::optional<Session::ReceiveSettings> reply;
  bool replyPending = false; // main thread only
  std::atomic<bool> ready{false};
};

// Transport only. Reader and writer hold no Session or World references.
struct ConnectionTransport {
  Socket socket;
  ReceiveMailbox inbox;
  // One main-thread producer, one network-thread consumer. Session hands owned
  // payloads/snapshots over through NetworkWriter::submit; only the writer
  // touches encoding/pending buffers or compacts already-sent bytes.
  OutboundQueue<> outbox;
  OutboundQueue<>::Batch encoding;
  std::size_t nextPacket = 0;
  Bytes pending;
  std::size_t sent = 0;
  std::optional<crypto::Aes128Cfb8> txCipher;
  std::atomic<bool> dead{false};
  std::atomic<bool> closing{false};
  std::atomic<bool> backpressureCounted{false};
  // Set by the writer once a closing connection's last byte was sent.
  std::atomic<bool> flushed{false};
  std::array<char, 256> diagnosticMessage{};
  std::atomic<bool> diagnosticReady{false};
  explicit ConnectionTransport(Socket accepted) : socket(std::move(accepted)) {}
};

std::string extractSocketPeerIp(SocketHandle s) {
  sockaddr_storage addr{};
#ifdef _WIN32
  int len = static_cast<int>(sizeof(addr));
#else
  socklen_t len = static_cast<socklen_t>(sizeof(addr));
#endif
  if (::getpeername(s, reinterpret_cast<sockaddr *>(&addr), &len) != 0)
    return {};
  char buf[INET6_ADDRSTRLEN]{};
  if (addr.ss_family == AF_INET) {
    const auto *sin = reinterpret_cast<const sockaddr_in *>(&addr);
    if (::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)))
      return std::string(buf);
  } else if (addr.ss_family == AF_INET6) {
    const auto *sin6 = reinterpret_cast<const sockaddr_in6 *>(&addr);
    if (::inet_ntop(AF_INET6, &sin6->sin6_addr, buf, sizeof(buf))) {
      std::string out(buf);
      if (out.starts_with("::ffff:"))
        out.erase(0, 7);
      return out;
    }
  }
  return {};
}

// Main/world-thread connection state: Session is owned exclusively on the
// main/world thread and detached/reset there before dropping the connection.
struct Connection {
  std::shared_ptr<ConnectionTransport> transport;
  std::unique_ptr<Session> session;
  SessionProgression progression;
  std::string peerIp;
  bool detached = false;
  bool loginChecked = false;
  bool playerDataLoaded = false;
  bool playerDatSavedOnDisconnect_ = false;
  bool advancementsSavedOnDisconnect_ = false;
  bool statsSavedOnDisconnect_ = false;
  bool playerSavedOnDisconnect_ = false;
  std::string playerUuidStr;
  std::set<std::array<std::int32_t, 4>> visibleCustomBossBars;
  std::optional<nbt::RootTag> loadedPlayerDoc;
  bool respawnForced = false;
  int effectiveOpLevel = 0;
  std::chrono::steady_clock::time_point lastActionWall{
      std::chrono::steady_clock::now()};
  bool hasActivitySnapshot = false;
  Vec3 lastActivityPos{};
  float lastActivityYaw = 0.0f;
  float lastActivityPitch = 0.0f;
  int lastActivitySlot = 0;
  int lastActivityContainerId = 0;
  bool lastActivitySneaking = false;
  bool lastActivitySprinting = false;
  std::array<ItemStack, 41> lastActivityInventory{};
  Connection(Socket accepted, World &world, const ProtocolData &data,
             ServerOptions options)
      : transport(std::make_shared<ConnectionTransport>(std::move(accepted))),
        session(std::make_unique<Session>(world, data, std::move(options))),
        peerIp(extractSocketPeerIp(transport->socket.get())) {
    std::weak_ptr<ConnectionTransport> weakTransport = transport;
    session->diagnostic = [weakTransport](std::string_view message) {
      auto t = weakTransport.lock();
      if (!t)
        return;
      // One bounded message slot: diagnostic IO must not stall a world callback.
      if (t->diagnosticReady.load(std::memory_order_acquire)) return;
      const auto length = std::min(message.size(), t->diagnosticMessage.size() - 1);
      std::copy_n(message.data(), length, t->diagnosticMessage.data());
      t->diagnosticMessage[length] = '\0';
      t->diagnosticReady.store(true, std::memory_order_release);
    };
  }
};

class NetworkReader {
  using Transport = std::shared_ptr<ConnectionTransport>;
  struct Peer {
    Transport transport;
    InboundStream stream;
    bool waiting = false;
    bool resume = false;
    bool ended = false;
  };
  const ProtocolData &data_;
  std::mutex mutex_;
  std::condition_variable wake_, received_;
  std::vector<Transport> added_;
  bool signalled_ = false;
  std::atomic<bool> stopping_{false};
  std::thread thread_;

  void notifyMain() {
    {
      std::lock_guard lock(mutex_);
      signalled_ = true;
    }
    received_.notify_one();
  }

  // Bound memory and per-pass work independently. At the high water mark
  // stop polling this socket and let TCP apply backpressure to this peer.
  bool readable(Peer &peer) {
    auto &box = peer.transport->inbox;
    std::optional<Session::ReceiveSettings> reply;
    {
      std::lock_guard lock(box.mutex);
      if (box.queue.size() >= 16 || box.bytes >= 4 * 1024 * 1024)
        return false;
      if (!peer.waiting)
        return true;
      if (!box.reply)
        return false;
      reply = std::exchange(box.reply, std::nullopt);
    }
    peer.stream.configure(std::move(*reply));
    peer.waiting = false;
    peer.resume = peer.stream.buffered();
    return true;
  }

  void pump(Peer &peer, short events) {
    auto &stream = peer.stream;
    ReceiveBatch batch;
    try {
      if (events & POLLNVAL) {
        batch.end = ReceiveBatch::PeerClosed;
      } else if (!peer.resume) {
        std::uint8_t buffer[65536];
        int count = recv(peer.transport->socket.get(),
                         reinterpret_cast<char *>(buffer), sizeof(buffer), 0);
        if (count < 0 && wouldBlock())
          return;
        if (count <= 0)
          batch.end = ReceiveBatch::PeerClosed;
        else
          stream.append({buffer, static_cast<std::size_t>(count)});
      }
      peer.resume = false;
      while (batch.end == ReceiveBatch::Open && stream.buffered()) {
        auto packet = stream.next(data_);
        if (!packet)
          break;
        batch.bytes += packet->decodedBytes;
        peer.waiting = packet->needsReply();
        batch.packets.push_back(std::move(*packet));
        if (peer.waiting)
          break;
        if (batch.packets.size() >= 256 || batch.bytes >= 1024 * 1024) {
          peer.resume = stream.buffered();
          break;
        }
      }
    } catch (const std::exception &) {
      batch.end = ReceiveBatch::Invalid;
    }
    peer.ended = batch.end != ReceiveBatch::Open;
    if (batch.packets.empty() && !peer.ended)
      return;
    auto &box = peer.transport->inbox;
    {
      std::lock_guard lock(box.mutex);
      box.bytes += batch.bytes;
      box.queue.push_back(std::move(batch));
      box.ready.store(true, std::memory_order_release);
    }
    notifyMain();
  }

  void run() {
    std::vector<Peer> peers;
    std::vector<pollfd> fds;
    std::vector<Peer *> owners;
    while (!stopping_.load(std::memory_order_acquire)) {
      std::erase_if(peers, [](const Peer &peer) {
        return peer.ended || peer.transport->dead.load(std::memory_order_acquire) ||
               peer.transport->closing.load(std::memory_order_acquire);
      });
      {
        std::unique_lock lock(mutex_);
        if (peers.empty())
          wake_.wait(lock, [&] { return stopping_.load() || !added_.empty(); });
        for (auto &transport : added_)
          peers.push_back({std::move(transport), {}});
        added_.clear();
      }
      fds.clear();
      owners.clear();
      bool progressed = false;
      for (auto &peer : peers) {
        if (!readable(peer))
          continue;
        if (peer.resume) {
          pump(peer, 0);
          progressed = true;
        } else {
          fds.push_back({peer.transport->socket.get(), POLLIN, 0});
          owners.push_back(&peer);
        }
      }
      if (fds.empty()) {
        if (!progressed) {
          std::unique_lock lock(mutex_);
          wake_.wait_for(lock, std::chrono::milliseconds(2));
        }
        continue;
      }
      const int timeout = progressed ? 0 : 2;
#ifdef _WIN32
      const int n = WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), timeout);
#else
      const int n = ::poll(fds.data(), fds.size(), timeout);
#endif
      if (n < 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      if (n > 0)
        for (std::size_t i = 0; i < fds.size(); ++i)
          if (fds[i].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))
            pump(*owners[i], fds[i].revents);
    }
  }

public:
  explicit NetworkReader(const ProtocolData &data) : data_(data), thread_([this]{ run(); }) {}
  ~NetworkReader() { stop(); }
  void stop() {
    {
      std::lock_guard lock(mutex_);
      stopping_.store(true, std::memory_order_release);
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
  }
  void add(const Transport &transport) {
    {
      std::lock_guard lock(mutex_);
      added_.push_back(transport);
    }
    wake_.notify_one();
  }
  void wait(int timeoutMs) {
    if (timeoutMs <= 0) return;
    std::unique_lock lock(mutex_);
    received_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&]{return signalled_;});
    signalled_ = false;
  }

  // One bounded batch per peer per main loop. Never hold a lock while running
  // game code, synchronizing chunks or waiting for online authentication.
  void drain(Connection &c) {
    auto &box = c.transport->inbox;
    if (box.ready.load(std::memory_order_acquire)) {
      ReceiveBatch batch;
      bool more;
      {
        std::lock_guard lock(box.mutex);
        batch = std::move(box.queue.front());
        box.queue.pop_front();
        box.bytes -= batch.bytes;
        more = !box.queue.empty();
        box.ready.store(more, std::memory_order_release);
      }
      if (more) notifyMain();
      for (auto &packet : batch.packets) {
        c.session->dispatch(packet);
        if (c.session->closed()) return;
        box.replyPending = packet.needsReply();
      }
      if (batch.end == ReceiveBatch::Invalid)
        c.session->disconnect("Invalid or unsupported protocol packet");
      else if (batch.end == ReceiveBatch::PeerClosed)
        c.transport->dead.store(true, std::memory_order_release);
    }
    if (box.replyPending && !c.session->closed()) {
      if (auto settings = c.session->takeReceiveSettings()) {
        {
          std::lock_guard lock(box.mutex);
          box.reply = std::move(settings);
        }
        box.replyPending = false;
        wake_.notify_one();
      }
    }
  }
};

// Matches Connection.sendPacket's event-loop handoff: immutable work is queued
// in order without a producer mutex. Socket readiness/encoding never run on the
// world thread. A slow connection owns its own bounded queue.
class NetworkWriter {
public:
  explicit NetworkWriter(bool unlimitedNetwork = false)
      : unlimitedNetwork_(unlimitedNetwork),
        producerThreadId_(std::this_thread::get_id()) {}
  ~NetworkWriter() { stop(); }
  void start() {
    assertProducerThread("NetworkWriter::start");
    thread_ = std::thread([this] { run(); });
  }
  void stop() {
    stopping_.store(true, std::memory_order_release);
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
  }
  // Only connection acceptance uses this lock, outside the simulation tick.
  void add(const std::shared_ptr<ConnectionTransport> &transport) {
    assertProducerThread("NetworkWriter::add");
    {
      std::lock_guard lock(mutex_);
      added_.push_back(transport);
    }
    wake_.notify_one();
  }
  void submit(const std::shared_ptr<ConnectionTransport> &transport,
              std::vector<OutPacket> packets) noexcept {
    assertProducerThread("NetworkWriter::submit");
    if (packets.empty() || transport->dead.load(std::memory_order_acquire)) return;
    if (!transport->outbox.tryPush(packets, !unlimitedNetwork_)) {
      recordBackpressureDisconnect(*transport);
      return;
    }
    wake_.notify_one();
  }
  void recordBackpressureDisconnect(ConnectionTransport &transport) noexcept {
    transport.dead.store(true, std::memory_order_release);
    if (!transport.backpressureCounted.exchange(true, std::memory_order_acq_rel))
      backpressureDisconnects_.fetch_add(1, std::memory_order_relaxed);
  }
  std::size_t backpressureDisconnects() const noexcept {
    return backpressureDisconnects_.load(std::memory_order_acquire);
  }
private:
  void assertProducerThread(const char *op) const noexcept {
    if (std::this_thread::get_id() != producerThreadId_) {
      std::fprintf(stderr, "FATAL: %s invoked off producer thread\n", op);
      std::abort();
    }
  }
  void assertWriterThread(const char *op) const noexcept {
    if (std::this_thread::get_id() != writerThreadId_) {
      std::fprintf(stderr, "FATAL: %s invoked off writer thread\n", op);
      std::abort();
    }
  }
  static void discard(ConnectionTransport &transport) {
    if (!transport.encoding.packets.empty())
      transport.outbox.complete(transport.encoding);
    while (transport.outbox.tryPop(transport.encoding))
      transport.outbox.complete(transport.encoding);
    transport.nextPacket = 0;
  }
  void run() {
    writerThreadId_ = std::this_thread::get_id();
    std::vector<std::shared_ptr<ConnectionTransport>> active, added;
    for (;;) {
      assertWriterThread("NetworkWriter::run");
      {
        std::lock_guard lock(mutex_);
        added.swap(added_);
      }
      for (auto &transport : added) active.push_back(std::move(transport));
      added.clear();
      if (stopping_.load(std::memory_order_acquire)) {
        for (auto &transport : active) discard(*transport);
        break;
      }
      for (auto &ptr : active) {
        auto &transport = *ptr;
        if (transport.diagnosticReady.load(std::memory_order_acquire)) {
          std::fprintf(stderr, "connection: %s\n", transport.diagnosticMessage.data());
          transport.diagnosticReady.store(false, std::memory_order_release);
        }
        if (transport.dead.load(std::memory_order_acquire)) {
          discard(transport);
          continue;
        }
        if (transport.sent == transport.pending.size()) {
          transport.pending.clear();
          transport.sent = 0;
        } else if (transport.sent >= 65536 &&
                   transport.sent >= transport.pending.size() / 2) {
          transport.pending.erase(transport.pending.begin(),
                                  transport.pending.begin() + transport.sent);
          transport.sent = 0;
        }
        // Netty-style writable watermark: retain ordered work rather than
        // repeatedly encoding more data for a socket that cannot drain.
        if (!unlimitedNetwork_ &&
            transport.pending.size() - transport.sent >= 1024 * 1024)
          continue;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
        for (int count = 0; unlimitedNetwork_ || count < 64; ++count) {
          if (transport.encoding.packets.empty()) {
            if (!transport.outbox.tryPop(transport.encoding)) break;
            transport.nextPacket = 0;
          }
          auto &packet = transport.encoding.packets[transport.nextPacket];
          try {
            if (packet.stillValid && !packet.stillValid()) {
              if (++transport.nextPacket == transport.encoding.packets.size())
                transport.outbox.complete(transport.encoding);
              continue;
            }
            if (transport.pending.size() == transport.sent) {
              transport.pending.clear();
              transport.sent = 0;
            }
            if (!unlimitedNetwork_ && !packet.deferred && packet.packetId >= 0) {
              const std::size_t estSize = packet.bytes.size() + 10;
              if (estSize > maxQueuedOutputBytes ||
                  transport.pending.size() - transport.sent >
                      maxQueuedOutputBytes - estSize) {
                recordBackpressureDisconnect(transport);
                break;
              }
            }
            const std::size_t prevSize = transport.pending.size();
            appendEncodedOutPacket(transport.pending, packet,
                                   transport.txCipher);
            if (!unlimitedNetwork_ &&
                transport.pending.size() - transport.sent >
                    maxQueuedOutputBytes) {
              transport.pending.resize(prevSize);
              recordBackpressureDisconnect(transport);
              break;
            }
          } catch (...) {
            transport.dead.store(true, std::memory_order_release);
            break;
          }
          if (++transport.nextPacket == transport.encoding.packets.size())
            transport.outbox.complete(transport.encoding);
          if (!unlimitedNetwork_ &&
              (transport.pending.size() - transport.sent >= 1024 * 1024 ||
               std::chrono::steady_clock::now() >= deadline))
            break;
        }
      }
      std::vector<pollfd> pollFds;
      std::vector<std::shared_ptr<ConnectionTransport>> pollTransports;
      pollFds.reserve(active.size());
      pollTransports.reserve(active.size());
      for (const auto &transport : active) {
        if (transport->dead.load() || transport->sent == transport->pending.size())
          continue;
        pollfd pfd{};
        pfd.fd = transport->socket.get();
        pfd.events = POLLOUT;
        pollFds.push_back(pfd);
        pollTransports.push_back(transport);
      }
      if (!pollFds.empty()) {
#ifdef _WIN32
        (void)WSAPoll(pollFds.data(), static_cast<ULONG>(pollFds.size()), 2);
#else
        (void)::poll(pollFds.data(), static_cast<nfds_t>(pollFds.size()), 2);
#endif
      }
      for (std::size_t i = 0; i < pollFds.size(); ++i) {
        const short revents = pollFds[i].revents;
        auto &transport = pollTransports[i];
        if ((revents & POLLNVAL) != 0) {
          transport->dead.store(true, std::memory_order_release);
          continue;
        }
        if ((revents & (POLLOUT | POLLERR | POLLHUP)) == 0)
          continue;
        const int count = static_cast<int>(::send(
            transport->socket.get(),
            reinterpret_cast<const char *>(transport->pending.data() +
                                           transport->sent),
            static_cast<int>(transport->pending.size() - transport->sent), 0));
        if (count > 0)
          transport->sent += static_cast<std::size_t>(count);
        else if (!wouldBlock())
          transport->dead.store(true, std::memory_order_release);
      }
      std::erase_if(active, [](const auto &transport) {
        if (transport->dead.load()) {
          discard(*transport);
          return true;
        }
        if (transport->closing.load(std::memory_order_acquire) &&
            transport->sent == transport->pending.size() &&
            transport->encoding.packets.empty() && transport->outbox.empty()) {
          transport->flushed.store(true, std::memory_order_release);
          return true;
        }
        return false;
      });
      std::unique_lock lock(mutex_);
      wake_.wait_for(lock, std::chrono::milliseconds(2), [&] {
        if (stopping_.load(std::memory_order_acquire) || !added_.empty()) return true;
        return std::any_of(active.begin(), active.end(), [this](const auto &transport) {
          return transport->dead.load() || transport->closing.load() ||
                 ((!transport->outbox.empty() || !transport->encoding.packets.empty()) &&
                  (unlimitedNetwork_ ||
                   transport->pending.size() - transport->sent < 1024 * 1024));
        });
      });
    }
  }
  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<std::shared_ptr<ConnectionTransport>> added_;
  std::atomic<bool> stopping_{false};
  bool unlimitedNetwork_ = false;
  std::thread::id producerThreadId_;
  std::thread::id writerThreadId_{};
  std::atomic<std::size_t> backpressureDisconnects_{0};
  std::thread thread_;
};

int integer(const std::string &value, int lo, int hi) {
  std::size_t consumed;
  int n = std::stoi(value, &consumed);
  if (consumed != value.size() || n < lo || n > hi)
    throw ProtocolError("invalid numeric argument");
  return n;
}
std::filesystem::path utf8Path(const std::string &value) {
  return std::filesystem::path(std::u8string(value.begin(), value.end()));
}
class TicketedWorldLock {
public:
  explicit TicketedWorldLock(const std::filesystem::path &directory) {
#if defined(__linux__)
    const auto path = directory / "session.lock";
    fd_ = ::open(path.c_str(), O_CREAT | O_RDWR, 0666);
    if (fd_ < 0)
      throw ProtocolError("cannot open session.lock: " + path.string());
    struct flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    lock.l_start = 0;
    lock.l_len = 0;
    if (::fcntl(fd_, F_SETLK, &lock) != 0) {
      ::close(fd_);
      fd_ = -1;
      throw ProtocolError("world is already locked: " + path.string());
    }
#else
    (void)directory;
    throw ProtocolError(
        "--ticketed-world write mode is currently supported only on Linux");
#endif
  }
  ~TicketedWorldLock() {
#if defined(__linux__)
    if (fd_ >= 0)
      ::close(fd_);
#endif
  }
  TicketedWorldLock(const TicketedWorldLock &) = delete;
  TicketedWorldLock &operator=(const TicketedWorldLock &) = delete;
private:
#if defined(__linux__)
  int fd_ = -1;
#endif
};

// These callbacks capture the NetworkWriter and connection list. Detach them
// before either dependency leaves scope on normal shutdown or exception unwind.
class NetworkTeardownGuard {
public:
  NetworkTeardownGuard() = default;
  void trackWorldSet(ServerWorldSet *worldSet) { worldSet_ = worldSet; }
  void track(World *world, WorldChunkManager *manager) {
    if (world)
      worlds_.push_back(world);
    if (manager)
      managers_.push_back(manager);
  }
  ~NetworkTeardownGuard() { detach(); }
  NetworkTeardownGuard(const NetworkTeardownGuard &) = delete;
  NetworkTeardownGuard &operator=(const NetworkTeardownGuard &) = delete;
  void detach() noexcept {
    if (worldSet_) {
      worldSet_->setPlayerPortalTransferHandler({});
      worldSet_->setWorldClockChangedHandler({});
      worldSet_ = nullptr;
    }
    commandBlockBindingStorage() = {};
    for (World *world : worlds_) {
      world->commandBlockExecutor = nullptr;
      world->observers().functionExecutor = {};
      world->observers().lightPublicationObserver = {};
      world->observers().lightChunkLifecycleObserver = {};
      world->observers().blockUpdateObserver = {};
      world->observers().blockEventObserver = {};
      world->observers().blockEntitySyncObserver = {};
      world->observers().blockUpdatesBroadcastObserver = {};
      world->observers().entityTrackingBroadcastObserver = {};
      world->observers().findConnectedPlayer = {};
      world->observers().entityAddedObserver = {};
      world->observers().entityRemovedObserver = {};
      world->observers().entityTakenObserver = {};
      world->observers().entityEventObserver = {};
      world->observers().entityEventTrackingOnlyObserver = {};
      world->observers().entityEventSelfOnlyObserver = {};
      world->observers().hurtAnimationObserver = {};
      world->observers().entityAnimateObserver = {};
      world->observers().blockDestructionObserver = {};
      world->observers().explosionObserver = {};
      world->observers().levelEventObserver = {};
      world->observers().soundObserver = {};
      world->observers().soundEntityObserver = {};
      world->observers().particleObserver = {};
      world->observers().titleObserver = {};
      world->observers().worldBorderObserver = {};
      world->observers().scoreboardObserver = {};
      world->observers().bossBarObserver = {};
      world->observers().entityLeashObserver = {};
      world->observers().damageEventObserver = {};
      world->observers().systemChatObserver = {};
      world->observers().fallingBlockLandObserver = {};
      world->observers().weatherEventObserver = {};
      world->observers().nightSkippedObserver = {};
      world->observers().summonedEntityObserver = {};
      world->observers().curedZombieVillagerObserver = {};
    }
    for (WorldChunkManager *manager : managers_) {
      manager->managedChunkInstalled = {};
      manager->managedChunkRemoved = {};
    }
  }
private:
  ServerWorldSet *worldSet_ = nullptr;
  std::vector<World *> worlds_;
  std::vector<WorldChunkManager *> managers_;
};

class FixtureCreeper final : public LivingEntity {
public:
  FixtureCreeper() : LivingEntity("minecraft:creeper") {}
  bool hurtServer(World &world, const DamageSource &source,
                  float amount) override {
    if (source.kind == DamageKind::Cramming)
      return false;
    return LivingEntity::hurtServer(world, source, amount);
  }
};

} // namespace
int runServer(int argc, char **argv) {
  try {
    tuff::memory::configureServerAllocator();
    const auto serverStartTime = std::chrono::steady_clock::now();
    const auto dialectResult = tuff::server::cli::classifyCliDialect(argc, argv);
    if (!dialectResult.ok) {
      std::cerr << dialectResult.error << std::endl;
      return dialectResult.exitCode;
    }
    const bool dedicatedMode =
        (dialectResult.dialect == tuff::server::cli::CliDialect::Dedicated);
    bool readOnlyMode = false;
    bool safeMode = false;
    std::optional<tuff::server::config::EffectiveConfig> effectiveConfig;
    std::optional<tuff::storage::WorldCompatReport> compatReport;
    std::unique_ptr<tuff::server::ServerLogger> serverLogger;
    std::optional<tuff::server::SessionLock> dedicatedLock;

    std::filesystem::path assets = TUFF_PROTOCOL_DIR, worldPath,
                          schematicPath, ticketedWorldPath, worldgenDirectory,
                          serverPropertiesPath, adminDir, serverDir = ".";
    PropertiesWriteMode propertiesWriteMode = PropertiesWriteMode::Preserve;
    std::int64_t watchdogMaxTickTimeMs = 0;
    std::optional<std::int64_t> requestedSeed;
    std::string bindHost = "127.0.0.1";
    bool worldgenDisabled = false;
    bool lightingDisabled = false;
    bool saveOnlyOnUnload = false;
    bool preserveBlockStateNbt = false;
    std::string requestedDimension;
    std::vector<std::filesystem::path> blockTagPacks;
    int port = 25565, maxTicks = 0, forceMargin = 2;
    int simulationDistance = 10;
    int worldgenThreads = 0;
    int entityCramCount = 100;
    int maxPlayers = 20;
    std::string motd = "Tuff — Minecraft 26.1 C++20 Server";
    bool explicitSpawn = false, explicitOffset = false;
    bool explicitViewDistance = false, explicitTicketViewDistance = false;
    bool explicitPort = false, explicitBindHost = false;
    bool explicitOnlineMode = false, explicitCompressionThreshold = false;
    bool explicitSimulationDistance = false;
    bool explicitCommandPermissionLevel = false;
    bool explicitMaxPlayers = false, explicitMotd = false;
    bool tickReportEnabled = true;
    bool consoleEnabled = true, fluidFixture = false, entityFixture = false,
         singlePlatform = false;
    LitematicOptions schematicOptions;
    AnvilLoadOptions anvilOptions;
    ServerOptions options;
    options.spawnPlayerEntity = true;
    LightWorkerOptions lightOptions;
    std::optional<ServerProperties> loadedProps;
    int defaultGameMode = 1;
    bool enableCommandBlock = true;
    int functionPermissionLevel = 2;
    bool pvpEnabled = true;
    bool allowFlight = false;
    int spawnProtection = 16;
    bool enforceSecureProfile = false;
    bool serverHardcore = false;
    bool worldHardcore = false;
    bool broadcastConsoleToOps = true;
    int maxWorldSize = 29999984;
    int pauseWhenEmptySeconds = 0;
    bool acceptsTransfers = false;
    PlayerListStore playerListStore;

    if (dedicatedMode) {
      const auto parsed = tuff::server::cli::parseDedicatedCli(argc, argv);
      if (!parsed.ok) {
        std::cerr << parsed.error << std::endl;
        return parsed.exitCode;
      }
      const auto &dopt = parsed.options;
      if (dopt.showHelp) {
        std::cout << tuff::server::cli::dedicatedHelpText();
        return 0;
      }
      if (dopt.listMods) {
        const auto list = tuff::server::compiledMods();
        if (dopt.listModsJson) {
          std::cout << list.json << '\n';
        } else {
          std::cout << tuff::server::cli::versionText(TUFF_ALLOCATOR_NAME)
                    << "Compiled Mods: " << list.entries.size() << '\n';
          for (const auto &mod : list.entries)
            std::cout << mod.id << "  " << mod.version << "  " << mod.target
                      << "  injections=" << mod.injections
                      << "  sites=" << mod.sites << '\n';
        }
        return 0;
      }
      if (dopt.showVersion) {
        std::cout << tuff::server::cli::versionText(TUFF_ALLOCATOR_NAME);
        return 0;
      }
      if (dopt.checkWorld.has_value()) {
        AssetLocateOptions locOpts;
        if (dopt.assetsDir.has_value())
          locOpts.cliAssetsDir = *dopt.assetsDir;
        locOpts.executableDir = AssetLocator::currentExecutableDir();
        const auto assetRes = AssetLocator::locate(locOpts);
        const auto layout = tuff::storage::WorldLayout::detect(*dopt.checkWorld);
        const bool lockedByOther =
            tuff::server::SessionLock::isLockedByOther(*dopt.checkWorld);
        const auto report = tuff::storage::assessWorld(
            layout, &assetRes, tuff::storage::AccessIntent::CheckOnly,
            dopt.checkWorldFull, lockedByOther);
        if (dopt.checkWorldJson)
          std::cout << report.formatJson() << std::endl;
        else
          std::cout << report.formatText() << std::endl;
        return report.exitCode();
      }

      serverDir =
          dopt.serverDir.empty() ? std::filesystem::path(".") : dopt.serverDir;
      tuff::server::EulaCheckOptions eulaOpts;
      eulaOpts.serverDir = serverDir;
      eulaOpts.configPath = dopt.configPath;
      eulaOpts.initSettings = dopt.initSettings;
      eulaOpts.acceptEulaCli = dopt.acceptEula;
      const auto eulaOut = tuff::server::runEulaAndInitFlow(eulaOpts);
      if (eulaOut.status == tuff::server::EulaOutcome::Status::InitializedExitZero) {
        std::cout << "[ServerMain/INFO]: Initialized configuration files in "
                  << serverDir.string() << " (eula.txt, server.properties, tuff.toml)"
                  << std::endl;
        return 0;
      }
      if (eulaOut.status == tuff::server::EulaOutcome::Status::NotAgreedExitOne) {
        for (const auto &line : eulaOut.promptLines)
          std::cout << line << std::endl;
        std::cout << "[Server thread/INFO]: 容器/CI 可设置 TUFF_EULA=TRUE 或使用 --accept-eula"
                  << std::endl;
        return 1;
      }
      if (eulaOut.status == tuff::server::EulaOutcome::Status::Error) {
        std::cerr << "[ServerMain/ERROR]: " << eulaOut.error << std::endl;
        return 1;
      }

      const std::filesystem::path tomlPath =
          dopt.configPath.has_value() ? *dopt.configPath : (serverDir / "tuff.toml");
      const auto tomlRes =
          tuff::server::config::loadOrCreateTuffToml(tomlPath);
      if (!tomlRes.ok) {
        std::cerr << "[ServerMain/ERROR]: Failed to parse " << tomlPath.string()
                  << ": " << tomlRes.error << std::endl;
        return 2;
      }
      const std::filesystem::path propsPath = serverDir / "server.properties";
      serverPropertiesPath = propsPath;
      const ServerProperties baseProps =
          ServerProperties::loadOrCreate(propsPath);

      tuff::server::config::EffectiveConfigInput cfgIn;
      cfgIn.dialect = tuff::server::cli::CliDialect::Dedicated;
      cfgIn.cli = dopt;
      cfgIn.toml = tomlRes.config;
      cfgIn.serverProperties = baseProps;
      cfgIn.eulaFileAgreed = eulaOut.eulaAgreed;
      cfgIn.eulaFileOrigin = eulaOut.eulaPath.string();
      const auto cfgRes = tuff::server::config::resolveEffectiveConfig(cfgIn);
      if (!cfgRes.ok) {
        std::cerr << "[ServerMain/ERROR]: Configuration error: " << cfgRes.error
                  << std::endl;
        return 2;
      }
      effectiveConfig = cfgRes.config;
      preserveBlockStateNbt = effectiveConfig->preserveBlockStateNbt.value;

      // Setup structured logger (aligns with §6.1).
      tuff::server::LoggerOptions logOpts;
      if (auto lv = tuff::server::parseLogLevel(effectiveConfig->loggingLevel.value))
        logOpts.minLevel = *lv;
      if (effectiveConfig->consoleColor.value == "always")
        logOpts.color = tuff::server::ColorMode::Always;
      else if (effectiveConfig->consoleColor.value == "never")
        logOpts.color = tuff::server::ColorMode::Never;
      else
        logOpts.color = tuff::server::ColorMode::Auto;
      logOpts.logDir = serverDir / effectiveConfig->loggingDir.value;
      logOpts.rotateDaily = (effectiveConfig->loggingRotate.value == "daily");
      logOpts.compressRotated = effectiveConfig->loggingCompress.value;
      logOpts.maxFiles = static_cast<std::size_t>(
          std::max(0, effectiveConfig->loggingMaxFiles.value));
      logOpts.async = false;
      serverLogger = std::make_unique<tuff::server::ServerLogger>(logOpts);

      serverLogger->info("ServerMain",
                         "Starting TuffMC (Minecraft 26.1, protocol 775, DataVersion 4786)");
      const auto mods = tuff::server::compiledMods();
      if (!mods.entries.empty())
        serverLogger->info("ServerMain", "Compiled Mods: " +
            std::to_string(mods.entries.size()) + " (manifest " +
            std::string(mods.digest.substr(0, 12)) + ")");
      serverLogger->info("ServerMain", effectiveConfig->formatStartupSummary());
      for (const auto &w : tomlRes.warnings)
        serverLogger->warn("ServerMain", w);
      for (const auto &w : effectiveConfig->warnings)
        serverLogger->warn("ServerMain", w);

      // 7-step AssetLocator discovery chain.
      AssetLocateOptions locOpts;
      if (dopt.assetsDir.has_value())
        locOpts.cliAssetsDir = *dopt.assetsDir;
      if (!effectiveConfig->assetsDir.value.empty())
        locOpts.tomlAssetsDir = std::filesystem::path(effectiveConfig->assetsDir.value);
      locOpts.executableDir = AssetLocator::currentExecutableDir();
      const auto assetRes = AssetLocator::locate(locOpts);
      if (!assetRes.ok) {
        serverLogger->error("ServerMain", assetRes.formatError());
        return 30;
      }
      serverLogger->info("ServerMain", assetRes.formatSummary());
      assets = assetRes.categoryPath("protocol775");
      if (std::filesystem::is_directory(assetRes.categoryPath("worldgen26_1")))
        worldgenDirectory = assetRes.categoryPath("worldgen26_1");

      // World compatibility preflight gate (A/B/C/D).
      const std::filesystem::path worldDir =
          serverDir / effectiveConfig->levelName.value;
      readOnlyMode = effectiveConfig->readOnly.value;
      safeMode = effectiveConfig->safeMode.value;
      auto layout = tuff::storage::WorldLayout::detect(worldDir);
      const bool lockedByOther =
          tuff::server::SessionLock::isLockedByOther(worldDir);
      auto accessIntent = readOnlyMode ? tuff::storage::AccessIntent::ReadOnly
                                       : tuff::storage::AccessIntent::ReadWrite;
      compatReport = tuff::storage::assessWorld(layout, &assetRes, accessIntent,
                                                false, lockedByOther);

      if (compatReport->tier == tuff::storage::CompatTier::D_Refuse) {
        serverLogger->error("Server thread", compatReport->formatText());
        return 30;
      }
      const bool needsForceUpgradePass =
          (compatReport->tier == tuff::storage::CompatTier::C_NeedsUpgrade) ||
          (!readOnlyMode &&
           compatReport->tier == tuff::storage::CompatTier::A_ReadWrite &&
           dopt.forceUpgrade &&
           (dopt.eraseCache || dopt.recreateRegionFiles));
      if (needsForceUpgradePass) {
        if (!dopt.forceUpgrade) {
          serverLogger->error("Server thread", compatReport->formatText());
          serverLogger->error(
              "Server thread",
              "旧版本存档需要升级：请先备份，然后使用 --forceUpgrade（会自动备份到 ../backups）。仅浏览可用 --read-only。");
          return 20;
        }
        tuff::storage::WorldUpgradeOptions upOpts;
        upOpts.worldRoot = worldDir;
        upOpts.backupsDir = serverDir / effectiveConfig->backupsDir.value;
        upOpts.createBackup = effectiveConfig->backupBeforeForceUpgrade.value;
        upOpts.verifyBackup = true;
        upOpts.eraseCache = dopt.eraseCache;
        upOpts.recreateRegionFiles = dopt.recreateRegionFiles;
        upOpts.progressCallback = [&](const tuff::storage::UpgradeProgress &p) {
          serverLogger->info("Server thread",
                             "Upgrading [" + p.phase + "] " + p.dimensionId +
                                 " chunks=" + std::to_string(p.upgradedChunks) +
                                 "/" + std::to_string(p.totalChunks));
        };
        const auto upRes = tuff::storage::WorldUpgrader::run(upOpts);
        if (!upRes.ok) {
          serverLogger->error("Server thread",
                              "World upgrade failed: " + upRes.errorMessage);
          return 30;
        }
        serverLogger->info("Server thread",
                           "World upgrade complete (backup=" +
                               upRes.backupArchivePath.string() +
                               ", upgraded_chunks=" +
                               std::to_string(upRes.upgradedChunks) + ")");
        layout = tuff::storage::WorldLayout::detect(worldDir);
        compatReport = tuff::storage::assessWorld(
            layout, &assetRes, accessIntent, false,
            tuff::server::SessionLock::isLockedByOther(worldDir));
        if (compatReport->tier == tuff::storage::CompatTier::D_Refuse ||
            compatReport->tier == tuff::storage::CompatTier::C_NeedsUpgrade) {
          serverLogger->error("Server thread", compatReport->formatText());
          return compatReport->exitCode();
        }
      }
      if (compatReport->tier == tuff::storage::CompatTier::B_ReadOnly) {
        readOnlyMode = true;
        if (lockedByOther) {
          serverLogger->warn("Server thread",
                             "World '" + worldDir.string() +
                                 "' appears to be in use by another process; continuing in [READ-ONLY] mode.");
        }
      }

      if (!readOnlyMode) {
        std::string lockErr;
        dedicatedLock =
            tuff::server::SessionLock::acquire(worldDir, &lockErr);
        if (!dedicatedLock.has_value()) {
          serverLogger->error(
              "Server thread",
              "世界 '" + worldDir.string() +
                  "' 正被另一个进程使用（session.lock 已锁定）：" + lockErr);
          return 30;
        }
      }

      // Apply effective config to runtime parameters.
      loadedProps = effectiveConfig->toServerProperties(baseProps);
      port = effectiveConfig->serverPort.value;
      bindHost = effectiveConfig->serverIp.value.empty()
                     ? std::string("0.0.0.0")
                     : effectiveConfig->serverIp.value;
      maxPlayers = effectiveConfig->maxPlayers.value;
      motd = effectiveConfig->motd.value;
      if (readOnlyMode && motd.find("[READ-ONLY]") == std::string::npos)
        motd += " [READ-ONLY]";
      options.onlineMode = effectiveConfig->onlineMode.value;
      options.viewDistance =
          std::clamp(effectiveConfig->viewDistance.value, 2, maxViewDistance);
      options.ticketViewDistance =
          std::clamp(effectiveConfig->viewDistance.value, 2, 32);
      simulationDistance =
          std::clamp(effectiveConfig->simulationDistance.value, 2, 32);
      options.compressionThreshold =
          effectiveConfig->networkCompressionThreshold.value;
      defaultGameMode = effectiveConfig->gamemode.value;
      enableCommandBlock = effectiveConfig->enableCommandBlock.value;
      functionPermissionLevel = effectiveConfig->functionPermissionLevel.value;
      pvpEnabled = effectiveConfig->pvp.value;
      allowFlight = effectiveConfig->allowFlight.value;
      spawnProtection = effectiveConfig->spawnProtection.value;
      enforceSecureProfile = effectiveConfig->enforceSecureProfile.value;
      serverHardcore = loadedProps->hardcore;
      worldHardcore = serverHardcore;
      broadcastConsoleToOps = loadedProps->broadcastConsoleToOps;
      maxWorldSize = std::clamp(loadedProps->maxWorldSize, 1, 29999984);
      pauseWhenEmptySeconds = loadedProps->pauseWhenEmptySeconds;
      acceptsTransfers = loadedProps->acceptsTransfers;
      worldgenThreads = std::max(0, effectiveConfig->threadsWorldgen.value);
      tickReportEnabled = false;
      ticketedWorldPath = worldDir;
      adminDir = serverDir;

      const std::string comp =
          effectiveConfig->storageRegionCompression.value == "inherit"
              ? effectiveConfig->regionFileCompression.value
              : effectiveConfig->storageRegionCompression.value;
      (void)tuff::region::configureCompression(comp);

      playerListStore.setDirectory(adminDir);
      propertiesWriteMode = effectiveConfig->propertiesWriteMode.value;
      if (!readOnlyMode) {
        playerListStore.setPropertiesPath(serverPropertiesPath,
                                          propertiesWriteMode);
      }
      playerListStore.setWarningCallback([&](std::string_view msg) {
        if (serverLogger)
          serverLogger->warn("Server thread", msg);
        else
          std::cerr << "[Server thread/WARN]: " << msg << '\n';
      });
      playerListStore.setWhitelistEnabled(effectiveConfig->whiteList.value);
      playerListStore.setEnforceWhitelist(
          effectiveConfig->enforceWhitelist.value);
      playerListStore.setMaxPlayers(maxPlayers);
      playerListStore.setDefaultOpLevel(
          effectiveConfig->opPermissionLevel.value);
      playerListStore.loadAll(/*createMissing=*/!readOnlyMode);
      watchdogMaxTickTimeMs = effectiveConfig->effectiveWatchdogMaxTickTimeMs();

      if (!std::filesystem::exists(layout.levelDat()) && !readOnlyMode) {
        requestedSeed = loadedProps->parsedLevelSeed().value_or(
            ServerProperties::generateRandomSeed());
      }

      serverLogger->info("Server thread",
                         "Starting minecraft server version 26.1");
      serverLogger->info("Server thread", "Loading properties");
      serverLogger->info("Server thread",
                         "Default game type: " +
                             std::to_string(defaultGameMode));
      serverLogger->info("Server thread",
                         "Starting Minecraft server on " +
                             (bindHost == "0.0.0.0" ? std::string("*") : bindHost) +
                             ":" + std::to_string(port));
      if (!options.onlineMode) {
        serverLogger->warn("Server thread",
                           "**** SERVER IS RUNNING IN OFFLINE/INSECURE MODE!");
        serverLogger->warn("Server thread",
                           "The server will make no attempt to authenticate usernames. Beware.");
      }
      serverLogger->info("Server thread",
                         "Preparing level \"" + effectiveConfig->levelName.value + "\"");
      serverLogger->info("Server thread",
                         "World compat: " +
                             std::string(tuff::storage::compatTierName(compatReport->tier)) +
                             " | layout " +
                             std::string(tuff::storage::layoutKindName(compatReport->layoutKind)));
    } else {
    for (int i = 1; i < argc; ++i) {
      const std::string arg = argv[i];
      if (arg == "--help") {
        std::cout
            << "tuff_server [--port 25565] [--bind 127.0.0.1] [--assets directory] "
               "[--server-properties file] [--admin-dir directory] "
               "[--max-players N] [--motd text]\n"
               "  [--world directory | --schematic file | "
               "--ticketed-world directory]\n"
               "  [--seed N] [--dimension namespace:path] [--chunk x,z ...] [--ticks N] "
               "[--spawn x,y,z] [--offset x,y,z] [--view-distance 3] "
               "[--force-margin 2]\n"
               "  [--allow-unsupported] [--skip-non-full-chunks]\n"
               "  [--fluid-basin] [--single-platform] [--no-console] "
               "[--no-network-limit] "
               "[--light-workers 1] [--ticket-view-distance 3] "
               "[--simulation-distance 10] [--command-permission-level 0] "
               "[--data-pack path ...] [--worldgen directory | --no-worldgen] "
               "[--worldgen-threads N] "
               "[--no-light] [--eager-autosave] [--preserve-block-state-nbt] "
               "[--wait-light-before-send] [--online-mode|--no-online-mode] [--compression-threshold N] [--region-compression deflate|lz4|none]\n"
               "Offline --world/--schematic modes do not save. "
               "--ticketed-world opens the overworld region and session.lock "
               "for writes; missing chunks are generated only when a "
               "26.1 worldgen asset directory is available.\n";
        return 0;
      }
      if (arg == "--no-console") {
        consoleEnabled = false;
        continue;
      }
      if (arg == "--no-tick-report") {
        tickReportEnabled = false;
        continue;
      }
      if (arg == "--no-network-limit") {
        options.unlimitedNetwork = true;
        continue;
      }
      if (arg == "--no-worldgen") {
        worldgenDisabled = true;
        continue;
      }
      if (arg == "--no-light") {
        lightingDisabled = true;
        continue;
      }
      if (arg == "--preserve-block-state-nbt") {
        preserveBlockStateNbt = true;
        continue;
      }
      if (arg == "--eager-autosave") {
        saveOnlyOnUnload = false;
        continue;
      }
      if (arg == "--wait-light-before-send") {
        options.sendChunksBeforeLightReady = false;
        continue;
      }
      if (arg == "--online-mode") {
        options.onlineMode = true;
        explicitOnlineMode = true;
        continue;
      }
      if (arg == "--no-online-mode") {
        options.onlineMode = false;
        explicitOnlineMode = true;
        continue;
      }
      if (arg == "--debug-redstone-kit") {
        options.grantDebugRedstoneKit = true;
        continue;
      }
      if (arg == "--allow-unsupported") {
        // Preview only: unimplemented schematic blocks become smooth_stone and
        // are reported on stdout as SUBSTITUTED lines.
        schematicOptions.substituteUnsupported = true;
        continue;
      }
      if (arg == "--skip-non-full-chunks") {
        anvilOptions.skipNonFullChunks = true;
        continue;
      }
      if (arg == "--fluid-basin") {
        // Validation fixture for validation/protocol775/backpressure_test.py:
        // a set of sealed 1x1 shafts whose falling water touches several Y
        // sections. It is not a world generator and does not run in normal use.
        fluidFixture = true;
        continue;
      }
      if (arg == "--entity-fixture") {
        entityFixture = true;
        continue;
      }
      if (arg == "--entity-cram-count") {
        if (i + 1 >= argc)
          throw ProtocolError("argument needs a value");
        entityCramCount = integer(argv[++i], 1, 5000);
        entityFixture = true;
        continue;
      }
      if (arg == "--single-platform") {
        singlePlatform = true;
        continue;
      }
      if (i + 1 >= argc)
        throw ProtocolError("argument needs a value");
      const std::string value = argv[++i];
      if (arg == "--port") {
        port = integer(value, 0, 65535);
        explicitPort = true;
      } else if (arg == "--server-properties")
        serverPropertiesPath = utf8Path(value);
      else if (arg == "--admin-dir")
        adminDir = utf8Path(value);
      else if (arg == "--max-players") {
        maxPlayers = integer(value, 0, 100000);
        explicitMaxPlayers = true;
      } else if (arg == "--motd") {
        motd = value;
        explicitMotd = true;
      } else if (arg == "--ticks")
        maxTicks = integer(value, 1, 10000000);
      else if (arg == "--assets")
        assets = utf8Path(value);
      else if (arg == "--data-pack")
        blockTagPacks.push_back(utf8Path(value));
      else if (arg == "--worldgen")
        worldgenDirectory = utf8Path(value);
      else if (arg == "--worldgen-threads")
        worldgenThreads = integer(value, 1, std::numeric_limits<int>::max());
      else if (arg == "--dimension")
        requestedDimension = normalizeDimensionId(value);
      else if (arg == "--world")
        worldPath = utf8Path(value);
      else if (arg == "--ticketed-world")
        ticketedWorldPath = utf8Path(value);
      else if (arg == "--seed") {
        std::size_t idx = 0;
        const long long parsed = std::stoll(value, &idx, 10);
        if (idx != value.size())
          throw ProtocolError("seed must be a 64-bit signed integer");
        requestedSeed = static_cast<std::int64_t>(parsed);
      } else if (arg == "--bind") {
        bindHost = value;
        explicitBindHost = true;
      } else if (arg == "--schematic")
        schematicPath = utf8Path(value);
      else if (arg == "--view-distance") {
        options.viewDistance = integer(value, 2, maxViewDistance);
        explicitViewDistance = true;
      } else if (arg == "--ticket-view-distance") {
        options.ticketViewDistance = integer(value, 2, 32);
        explicitTicketViewDistance = true;
      } else if (arg == "--simulation-distance") {
        simulationDistance = integer(value, 2, 32);
        explicitSimulationDistance = true;
      } else if (arg == "--force-margin")
        forceMargin = integer(value, 0, 16);
      else if (arg == "--light-workers") {
        if (integer(value, 1, 2) != 1)
          throw ProtocolError("--light-workers only supports one worker");
      } else if (arg == "--command-permission-level") {
        options.commandPermissionLevel = integer(value, 0, 4);
        explicitCommandPermissionLevel = true;
      } else if (arg == "--offset") {
        std::istringstream in(value);
        char a, b;
        if (!(in >> schematicOptions.offset.x >> a >>
              schematicOptions.offset.y >> b >> schematicOptions.offset.z) ||
            a != ',' || b != ',' || !in.eof() ||
            std::abs(static_cast<long long>(schematicOptions.offset.x)) >
                29999984 ||
            std::abs(static_cast<long long>(schematicOptions.offset.z)) >
                29999984)
          throw ProtocolError(
              "offset must be integer x,y,z within world bounds");
        explicitOffset = true;
      } else if (arg == "--chunk") {
        const auto comma = value.find(',');
        if (comma == std::string::npos)
          throw ProtocolError("chunk must be x,z");
        options.chunks.emplace_back(
            integer(value.substr(0, comma), -1874999, 1874999),
            integer(value.substr(comma + 1), -1874999, 1874999));
      } else if (arg == "--spawn") {
        explicitSpawn = true;
        std::istringstream in(value);
        char a, b;
        if (!(in >> options.spawn.x >> a >> options.spawn.y >> b >>
              options.spawn.z) ||
            a != ',' || b != ',' || !in.eof() ||
            !std::isfinite(options.spawn.x) ||
            !std::isfinite(options.spawn.y) ||
            !std::isfinite(options.spawn.z) ||
            std::abs(options.spawn.x) > 29999984 ||
            std::abs(options.spawn.z) > 29999984 ||
            std::abs(options.spawn.y) > 20000000)
          throw ProtocolError("spawn must be finite x,y,z");
      } else if (arg == "--compression-threshold") {
        options.compressionThreshold =
            integer(value, -1, static_cast<int>(maxUncompressedFrameSize));
        explicitCompressionThreshold = true;
      } else if (arg == "--region-compression") {
        if (!tuff::region::configureCompression(value))
          throw ProtocolError(
              "region-compression must be deflate, lz4, or none");
      } else
        throw ProtocolError("unknown argument " + arg);
    }
    if (!serverPropertiesPath.empty()) {
      loadedProps = ServerProperties::loadOrCreate(serverPropertiesPath);
      if (!explicitPort)
        port = loadedProps->serverPort;
      if (!explicitBindHost)
        bindHost = loadedProps->serverIp.empty() ? std::string("0.0.0.0")
                                                 : loadedProps->serverIp;
      if (!explicitMaxPlayers)
        maxPlayers = loadedProps->maxPlayers;
      if (!explicitMotd)
        motd = loadedProps->motd;
      if (!explicitOnlineMode)
        options.onlineMode = loadedProps->onlineMode;
      if (!explicitViewDistance)
        options.viewDistance =
            std::clamp(loadedProps->viewDistance, 2, maxViewDistance);
      if (!explicitTicketViewDistance)
        options.ticketViewDistance =
            std::clamp(loadedProps->viewDistance, 2, 32);
      if (!explicitSimulationDistance)
        simulationDistance =
            std::clamp(loadedProps->simulationDistance, 2, 32);
      if (!explicitCompressionThreshold)
        options.compressionThreshold =
            loadedProps->networkCompressionThreshold;
      defaultGameMode = loadedProps->gamemode;
      enableCommandBlock = loadedProps->enableCommandBlock;
      functionPermissionLevel = loadedProps->functionPermissionLevel;
      pvpEnabled = loadedProps->pvp;
      allowFlight = loadedProps->allowFlight;
      spawnProtection = loadedProps->spawnProtection;
      enforceSecureProfile = loadedProps->enforceSecureProfile;
      serverHardcore = loadedProps->hardcore;
      worldHardcore = serverHardcore;
      broadcastConsoleToOps = loadedProps->broadcastConsoleToOps;
      maxWorldSize = std::clamp(loadedProps->maxWorldSize, 1, 29999984);
      pauseWhenEmptySeconds = loadedProps->pauseWhenEmptySeconds;
      acceptsTransfers = loadedProps->acceptsTransfers;
      if (adminDir.empty()) {
        adminDir = serverPropertiesPath.parent_path().empty()
                       ? std::filesystem::path(".")
                       : serverPropertiesPath.parent_path();
      }
      serverDir = adminDir;
      playerListStore.setDirectory(adminDir);
      playerListStore.setPropertiesPath(serverPropertiesPath,
                                        propertiesWriteMode);
      playerListStore.setWarningCallback([](std::string_view msg) {
        std::cerr << "[Server thread/WARN]: " << msg << '\n';
      });
      playerListStore.setWhitelistEnabled(loadedProps->whiteList);
      playerListStore.setEnforceWhitelist(loadedProps->enforceWhitelist);
      playerListStore.setMaxPlayers(maxPlayers);
      playerListStore.setDefaultOpLevel(loadedProps->opPermissionLevel);
      playerListStore.loadAll(/*createMissing=*/true);
      if (auto it = loadedProps->extraProperties.find("max-tick-time");
          it != loadedProps->extraProperties.end()) {
        try {
          std::size_t idx = 0;
          const long long parsedMax = std::stoll(it->second, &idx, 10);
          if (idx == it->second.size() && parsedMax > 0)
            watchdogMaxTickTimeMs = static_cast<std::int64_t>(parsedMax);
        } catch (...) {
        }
      }
    } else if (!adminDir.empty()) {
      serverDir = adminDir;
      playerListStore.setDirectory(adminDir);
      playerListStore.setWarningCallback([](std::string_view msg) {
        std::cerr << "[Server thread/WARN]: " << msg << '\n';
      });
      playerListStore.setMaxPlayers(maxPlayers);
      playerListStore.loadAll(/*createMissing=*/true);
    } else {
      playerListStore.setDirectory(".");
      playerListStore.setWarningCallback([](std::string_view msg) {
        std::cerr << "[Server thread/WARN]: " << msg << '\n';
      });
      playerListStore.setMaxPlayers(maxPlayers);
      playerListStore.loadAll(/*createMissing=*/false);
    }
    } // end Dev dialect parsing
    (void)pvpEnabled;
    (void)enforceSecureProfile;
    options.allowFlight = allowFlight;
    options.acceptsTransfers = acceptsTransfers;
    options.spawnProtectionRadius = spawnProtection;
    if (safeMode) {
      if (serverLogger) {
        serverLogger->warn(
            "Server thread",
            "Safe mode active, only vanilla datapack will be loaded");
      } else {
        std::cerr << "[Server thread/WARN]: Safe mode active, only vanilla "
                     "datapack will be loaded\n";
      }
      blockTagPacks.clear();
    }
    const int sourceModes = int(!worldPath.empty()) +
                            int(!schematicPath.empty()) +
                            int(!ticketedWorldPath.empty());
    if (sourceModes > 1)
      throw ProtocolError(
          "choose exactly one of --world, --schematic, --ticketed-world");
    if (!ticketedWorldPath.empty()) {
      if (fluidFixture || explicitOffset || !options.chunks.empty())
        throw ProtocolError(
            "--ticketed-world is incompatible with --chunk, --offset and "
            "--fluid-basin");
    } else if (requestedSeed.has_value()) {
      throw ProtocolError("--seed requires --ticketed-world");
    }
    if (requestedSeed.has_value()) {
      if (!explicitViewDistance)
        options.viewDistance = maxViewDistance;
      if (!explicitTicketViewDistance)
        options.ticketViewDistance = maxViewDistance;
    }
    if (schematicPath.empty() && explicitOffset)
      throw ProtocolError("--offset requires --schematic");
    if (anvilOptions.skipNonFullChunks && worldPath.empty())
      throw ProtocolError("--skip-non-full-chunks requires --world");
    if (worldgenDisabled)
      worldgenDirectory.clear();
    else if (worldgenDirectory.empty()) {
      const std::filesystem::path candidate =
          std::filesystem::path(assets).parent_path() / "worldgen26_1";
      if (std::filesystem::is_directory(candidate))
        worldgenDirectory = candidate;
    }
    if (options.onlineMode && !options.rsaKeyPair) {
      options.rsaKeyPair = std::make_shared<const crypto::RsaKeyPair>(
          crypto::generateRsa1024KeyPair());
    }
    if (loadedProps && !ticketedWorldPath.empty() && !requestedSeed.has_value() &&
        !std::filesystem::exists(ticketedWorldPath / "level.dat")) {
      requestedSeed = loadedProps->parsedLevelSeed();
    }
    std::optional<PlayerDataStorage> playerDataStorage;
    if (!ticketedWorldPath.empty())
      playerDataStorage.emplace(ticketedWorldPath);
    ProtocolData data(assets);
    std::unique_ptr<World> standaloneWorld;
    std::optional<ServerWorldSet> worldSet;
    const auto explicitBlockTagPacks = blockTagPacks;
    auto selectPacks = [&](const std::filesystem::path &path,
                           const nbt::RootTag &root) {
      if (safeMode) {
        blockTagPacks.clear();
        return;
      }
      auto selection = selectWorldDataPacks(path, root);
      for (const auto &message : selection.diagnostics)
        std::cerr << "BLOCK_TAGS: " << message << std::endl;
      blockTagPacks = std::move(selection.paths);
      blockTagPacks.insert(blockTagPacks.end(), explicitBlockTagPacks.begin(),
                           explicitBlockTagPacks.end());
    };
    auto configureDimensionOptions =
        [&](const DimensionStem &stem, const std::vector<DimensionStem> &all,
            const worldgen::ChunkGenerator *generator = nullptr) {
      options.dimensionId = stem.id;
      options.dimensionTypeId =
          stem.type.id.empty() ? stem.typeId : stem.type.id;
      options.seaLevel =
          generator ? generator->seaLevel() : stem.type.defaultSeaLevel;
      options.availableDimensions.clear();
      for (const auto &entry : all)
        options.availableDimensions.push_back(entry.id);
    };
    auto createStandaloneWorld = [&](const DimensionTypeSpec &spec,
                                     std::string_view dimId) {
      standaloneWorld =
          std::make_unique<World>(spec, 1000000, dimId);
    };
    auto loadBlockTagsInto = [&](World &targetWorld) {
      if (blockTagPacks.empty())
        return;
      const auto reload = targetWorld.reloadTags(blockTagPacks);
      for (const auto &message : reload.diagnostics)
        std::cerr << "TAGS: " << message << std::endl;
      if (!reload.applied)
        throw ProtocolError("cannot load tag packs");
      std::cout << "BLOCK_TAGS loaded packs=" << blockTagPacks.size()
                << std::endl;
    };
    const auto ticketRecordLess = [](const PersistentTicketRecord &a,
                                     const PersistentTicketRecord &b) {
      return std::tie(a.x, a.z, a.type, a.level, a.ticksLeft) <
             std::tie(b.x, b.z, b.type, b.level, b.ticksLeft);
    };
    // The lock outlives the world set so exception unwinding still protects the
    // managers' best-effort final save.
    std::unique_ptr<TicketedWorldLock> ticketedLock;
    DimensionLevel *primaryTicketedLevel = nullptr;
    if (!ticketedWorldPath.empty()) {
      if (requestedSeed.has_value()) {
        if (ensureWorldDirectory(ticketedWorldPath, *requestedSeed)) {
          if (loadedProps.has_value()) {
            applyNewWorldPropertiesToLevelDat(ticketedWorldPath, *loadedProps);
          }
          std::cout << "TICKETED_WORLD_CREATED seed=" << *requestedSeed
                    << " path=" << ticketedWorldPath.string() << std::endl;
        }
      }
      if (!dedicatedMode)
        ticketedLock = std::make_unique<TicketedWorldLock>(ticketedWorldPath);
      const std::string targetDim = requestedDimension.empty()
                                        ? std::string("minecraft:overworld")
                                        : requestedDimension;
      ServerWorldOptions worldOpts;
      worldOpts.withChunkManagers = true;
      worldOpts.viewDistance = options.ticketViewDistance;
      worldOpts.simulationDistance = simulationDistance;
      worldOpts.extraBlockTagPacks =
          safeMode ? std::vector<std::filesystem::path>{}
                   : explicitBlockTagPacks;
      worldOpts.worldgenDirectory = worldgenDirectory;
      worldOpts.worldgenThreads = worldgenThreads;
      worldOpts.saveOnlyOnUnload = saveOnlyOnUnload;
      worldOpts.preserveBlockStateNbt = preserveBlockStateNbt;
      worldOpts.readOnly = readOnlyMode;
      {
        ScopedSafeModeWorldOpen safeModeGuard(safeMode);
        worldSet = ServerWorldSet::open(ticketedWorldPath, worldOpts);
      }
      if (safeMode)
        blockTagPacks.clear();
      worldHardcore = readLevelHardcoreFlag(worldSet->metadata().levelRoot)
                          .value_or(serverHardcore);
      options.hardcore = worldHardcore;
      for (const auto &level : worldSet->levels()) {
        if (level && level->world)
          level->world->worldBorder().setAbsoluteMaxSize(maxWorldSize);
      }
      if (requestedSeed.has_value() &&
          worldSet->metadata().seed != *requestedSeed) {
        throw ProtocolError(
            "--seed (" + std::to_string(*requestedSeed) +
            ") does not match existing world seed (" +
            std::to_string(worldSet->metadata().seed) + ")");
      }
      if (!worldgenDirectory.empty()) {
        options.isFlat = false;
        options.hashedSeed = obfuscateSeed(worldSet->metadata().seed);
      }
      std::cout << "TICKETED_WORLDGEN "
                << (worldgenDirectory.empty()
                        ? std::string("disabled")
                        : worldgenDirectory.string())
                << " worldgen_threads="
                << (worldgenThreads > 0 ? std::to_string(worldgenThreads)
                                        : std::string("auto"))
                << std::endl;
      for (const auto &message : worldSet->dataPackSelection().diagnostics)
        std::cerr << "BLOCK_TAGS: " << message << std::endl;
      blockTagPacks = worldSet->blockTagPacks();
      if (!blockTagPacks.empty())
        std::cout << "BLOCK_TAGS loaded packs=" << blockTagPacks.size()
                  << std::endl;
      primaryTicketedLevel = worldSet->find(targetDim);
      if (!primaryTicketedLevel || !primaryTicketedLevel->chunkManager) {
        throw ProtocolError("--ticketed-world has no region for " + targetDim);
      }
      configureDimensionOptions(primaryTicketedLevel->stem,
                                worldSet->metadata().dimensions,
                                primaryTicketedLevel->generator.get());
      World &pw = *primaryTicketedLevel->world;
      std::cout << "TICKETED_GAME_RULES advanceTime="
                << worldSet->metadata().gameRules.advanceTime
                << " tntExplodes=" << pw.rules.tntExplodes
                << " waterSourceConversion=" << pw.rules.waterSourceConversion
                << " lavaSourceConversion=" << pw.rules.lavaSourceConversion
                << " randomTickSpeed=" << pw.rules.randomTickSpeed
                << std::endl;
      for (const BuiltinWorldClock clock :
           {BuiltinWorldClock::Overworld, BuiltinWorldClock::TheEnd}) {
        const WorldClockState &state =
            worldSet->metadata().worldClocks.state(clock);
        std::cout << "TICKETED_WORLD_CLOCK "
                  << (clock == BuiltinWorldClock::Overworld
                          ? "minecraft:overworld"
                          : "minecraft:the_end")
                  << " total_ticks=" << state.totalTicks
                  << " partial_tick=" << state.partialTick
                  << " rate=" << state.rate
                  << " paused=" << (state.paused ? 1 : 0) << std::endl;
      }
      std::sort(primaryTicketedLevel->initialTickets.begin(),
                primaryTicketedLevel->initialTickets.end(), ticketRecordLess);
      if (!primaryTicketedLevel->initialTickets.empty()) {
        std::cout << "TICKETED_TICKETS_LOADED "
                  << primaryTicketedLevel->initialTickets.size() << std::endl;
      }
      std::cout << "TICKETED_DIMENSIONS count=" << worldSet->levels().size()
                << " initial=" << primaryTicketedLevel->stem.id << std::endl;
    } else if (!worldPath.empty()) {
      const WorldMetadata meta = loadWorldMetadata(worldPath);
      const std::string targetDim = requestedDimension.empty()
                                        ? std::string("minecraft:overworld")
                                        : requestedDimension;
      const DimensionStem *stem = meta.findDimension(targetDim);
      if (!stem)
        throw ProtocolError("--world does not contain dimension " + targetDim);
      createStandaloneWorld(stem->type, stem->id);
      worldHardcore =
          readLevelHardcoreFlag(meta.levelRoot).value_or(serverHardcore);
      options.hardcore = worldHardcore;
      standaloneWorld->worldBorder().setAbsoluteMaxSize(maxWorldSize);
      configureDimensionOptions(*stem, meta.dimensions);
      selectPacks(worldPath, meta.levelRoot);
      loadBlockTagsInto(*standaloneWorld);
    } else {
      DimensionStem stem{"minecraft:overworld", "minecraft:overworld",
                         overworldDimensionType()};
      if (!requestedDimension.empty()) {
        const auto builtin = findBuiltinDimensionType(requestedDimension);
        if (!builtin)
          throw ProtocolError("unknown builtin dimension for standalone mode: " +
                              requestedDimension);
        stem.id = requestedDimension;
        stem.typeId = requestedDimension;
        stem.type = *builtin;
      }
      createStandaloneWorld(stem.type, stem.id);
      worldHardcore = serverHardcore;
      options.hardcore = worldHardcore;
      standaloneWorld->worldBorder().setAbsoluteMaxSize(maxWorldSize);
      configureDimensionOptions(stem, {stem});
      loadBlockTagsInto(*standaloneWorld);
    }
    World &world = worldSet ? *primaryTicketedLevel->world : *standaloneWorld;
    if (effectiveConfig && effectiveConfig->immediateMobRemoval.value) {
      if (worldSet) {
        for (const auto &level : worldSet->levels())
          if (level && level->world)
            level->world->immediateMobRemoval = true;
      } else {
        world.immediateMobRemoval = true;
      }
      serverLogger->info("ServerMain", "Immediate mob removal enabled");
    }
    if (!schematicPath.empty()) {
      if (!options.chunks.empty())
        throw ProtocolError(
            "--schematic loads its complete simulation region; omit --chunk");
      // A schematic generator's DataVersion is not trusted. Check every used
      // state against the actual 26.1 registry before mutating the world.
      schematicOptions.validateState = [&](const BlockState &state) {
        data.registry.stateId(state);
      };
      auto imported = loadLitematic(schematicPath, schematicOptions);
      importWorld(imported.world, world);
      const int minChunkX =
          static_cast<int>(std::floor(imported.min.x / 16.0)) - forceMargin;
      const int minChunkZ =
          static_cast<int>(std::floor(imported.min.z / 16.0)) - forceMargin;
      const int maxChunkX =
          static_cast<int>(std::floor((imported.maxExclusive.x - 1) / 16.0)) +
          forceMargin;
      const int maxChunkZ =
          static_cast<int>(std::floor((imported.maxExclusive.z - 1) / 16.0)) +
          forceMargin;
      // Explicit empty forced chunks allow movement across the schematic edge;
      // this does not generate terrain or add loading tickets.
      for (int x = minChunkX; x <= maxChunkX; ++x)
        for (int z = minChunkZ; z <= maxChunkZ; ++z) {
          world.loadChunk(x, z);
          options.chunks.emplace_back(x, z);
        }
      if (!explicitSpawn) {
        options.spawn = {
            imported.min.x +
                std::min(8.5, imported.maxExclusive.x - imported.min.x - 0.5),
            std::min(double(world.maxY() - 1), imported.maxExclusive.y + 4.0),
            imported.min.z +
                std::min(8.5, imported.maxExclusive.z - imported.min.z - 0.5)};
      }
      std::cout << "SCHEMATIC regions=" << imported.regionCount
                << " blocks=" << imported.world.blocks.size()
                << " anvils_replaced=" << imported.replacedAnvils
                << " signs_skipped=" << imported.skippedSigns
                << " sign_block_entities_skipped="
                << imported.skippedSignBlockEntities
                << " entities=" << world.entities.size()
                << " independent_entity_uuids="
                << imported.regeneratedEntityUuids
                << " source_data_version=" << imported.sourceDataVersion
                << " forced_chunks=" << options.chunks.size()
                << " offset=" << schematicOptions.offset.x << ','
                << schematicOptions.offset.y << ',' << schematicOptions.offset.z
                << " spawn=" << options.spawn.x << ',' << options.spawn.y << ','
                << options.spawn.z << std::endl;
      for (const auto &[name, count] : imported.substitutedBlocks)
        std::cout << "SUBSTITUTED " << name << " x" << count
                  << " -> minecraft:smooth_stone" << std::endl;
      for (const auto &[name, count] : imported.skippedUnsupportedBlockTicks)
        std::cout << "SKIPPED unsupported_block_tick=" << name
                  << " count=" << count << std::endl;
      for (const auto &[name, count] : imported.skippedUnsupportedFluidTicks)
        std::cout << "SKIPPED unsupported_fluid_tick=" << name
                  << " count=" << count << std::endl;
      if (imported.skippedUnsupportedBlockEntities ||
          imported.skippedUnsupportedEntities)
        std::cout << "SKIPPED unsupported_block_entities="
                  << imported.skippedUnsupportedBlockEntities
                  << " unsupported_entities="
                  << imported.skippedUnsupportedEntities << std::endl;
    } else if (!worldPath.empty()) {
      phmap::flat_hash_set<std::uint64_t> requestedChunks;
      requestedChunks.reserve(options.chunks.size());
      for (const auto &[cx, cz] : options.chunks)
        requestedChunks.insert(packChunkPosKey(cx, cz));
      if (!requestedChunks.empty()) {
        anvilOptions.chunkFilter = [&requestedChunks](int cx, int cz) {
          return requestedChunks.contains(packChunkPosKey(cx, cz));
        };
      }
      const std::filesystem::path regionDir =
          dimensionRegionDirectory(worldPath, world.dimensionId());
      if (!std::filesystem::is_directory(regionDir)) {
        throw ProtocolError("--world has no region directory for " +
                            world.dimensionId() + ": " + regionDir.string());
      }
      const AnvilWorldImportSummary summary =
          loadAnvilWorldInto(worldPath, regionDir, world, anvilOptions);
      if (options.chunks.empty()) {
        options.chunks = summary.loadedChunks;
      } else {
        for (auto [x, z] : options.chunks)
          if (!world.isChunkLoaded(x, z))
            throw ProtocolError("requested chunk absent from save");
      }
      std::cout << "WORLD loaded_chunks=" << summary.loadedChunks.size()
                << " skipped_non_full_chunks=" << summary.skippedNonFullChunks
                << " block_ticks=" << summary.loadedBlockTicks
                << " fluid_ticks=" << summary.loadedFluidTicks
                << " block_entities=" << summary.loadedBlockEntities
                << " entities=" << summary.loadedEntities << std::endl;
    } else if (worldSet) {
      // Opt-in async managed world. startup read only metadata; region reads
      // happen on each dimension's lifecycle worker.
    } else {
      if (options.chunks.empty()) {
        const int radius = singlePlatform ? options.viewDistance : 1;
        for (int x = -radius; x <= radius; ++x)
          for (int z = -radius; z <= radius; ++z)
            options.chunks.emplace_back(x, z);
      }
      // Explicit in-memory demonstration fixture, not a world generator.
      for (auto [cx, cz] : options.chunks) {
        world.loadChunk(cx, cz);
        if (!singlePlatform || (cx == 0 && cz == 0)) {
          for (int x = 0; x < 16; ++x)
            for (int z = 0; z < 16; ++z)
              world.rawSetBlock({cx * 16 + x, 64, cz * 16 + z},
                                defaultState("smooth_stone"));
        }
      }
      if (fluidFixture) {
        std::size_t columns = 0;
        for (auto [cx, cz] : options.chunks) {
          const int bx = cx * 16 + 8, bz = cz * 16 + 8;
          // A sealed vertical shaft: floor at y=48, air from y=49..63, and a
          // stone ring around each shaft cell. Falling water therefore writes
          // into the lower section (y=48..63) as well as the source section.
          world.rawSetBlock({bx, 48, bz}, defaultState("smooth_stone"));
          for (int y = 49; y <= 63; ++y) {
            world.rawSetBlock({bx, y, bz}, Blocks::AIR.defaultState());
            for (int dx = -1; dx <= 1; ++dx)
              for (int dz = -1; dz <= 1; ++dz)
                if (dx || dz)
                  world.rawSetBlock({bx + dx, y, bz + dz},
                                    defaultState("smooth_stone"));
          }
          for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz)
              if (dx || dz)
                world.rawSetBlock({bx + dx, 64, bz + dz},
                                  defaultState("smooth_stone"));
          world.rawSetBlock({bx, 64, bz}, Blocks::AIR.defaultState());
          // A small surface pool in the same chunk writes within the source
          // section (y=64..79), while the shaft writes into y=48..63.
          for (int dx = -1; dx <= 1; ++dx)
            for (int dz = -1; dz <= 1; ++dz) {
              world.rawSetBlock({bx + 4 + dx, 63, bz + 4 + dz},
                                defaultState("smooth_stone"));
              world.rawSetBlock({bx + 4 + dx, 64, bz + 4 + dz},
                                Blocks::AIR.defaultState());
            }
          // Normal placement path: onPlace queues the first fluid tick.
          world.setBlock({bx, 64, bz},
                         defaultState("water").with("level", "0"));
          world.setBlock({bx + 4, 64, bz + 4},
                         defaultState("water").with("level", "0"));
          ++columns;
        }
        std::cout << "FLUID_FIXTURE columns=" << columns
                  << " y=48..64 source_section=4 lower_section=3"
                  << std::endl;
      }
      if (entityFixture) {
        auto buildGlassCage = [&](int cx, int cz) {
          for (int y = 65; y <= 67; ++y) {
            world.setBlock({cx - 1, y, cz}, defaultState("glass"), 0);
            world.setBlock({cx + 1, y, cz}, defaultState("glass"), 0);
            world.setBlock({cx, y, cz - 1}, defaultState("glass"), 0);
            world.setBlock({cx, y, cz + 1}, defaultState("glass"), 0);
          }
          world.setBlock({cx, 68, cz}, defaultState("glass"), 0);
        };
        // Cage 1 at (4, 65, 8): N creepers ignoring cramming damage.
        buildGlassCage(4, 8);
        for (int i = 0; i < entityCramCount; ++i) {
          auto creeper = std::make_shared<FixtureCreeper>();
          const double ox = 4.5 + ((i % 5) - 2) * 0.04;
          const double oz = 8.5 + (((i / 5) % 5) - 2) * 0.04;
          creeper->setPos(ox, 65.0, oz);
          world.addEntity(creeper);
        }
        // Cage 2 at (12, 65, 8): 200 non-pushable items + 20 armor stands + 2 creepers.
        buildGlassCage(12, 8);
        for (int i = 0; i < 200; ++i) {
          auto item = std::make_shared<ItemEntity>(
              world, Vec3{12.5, 65.0, 8.5}, itemStack(Items::COBBLESTONE, 64));
          item->setDeltaMovement(0.0, 0.0, 0.0);
          item->pickupDelay = 32767;
          item->age = -32768;
          world.addEntity(item);
        }
        for (int i = 0; i < 20; ++i) {
          auto stand = std::make_shared<ArmorStand>(world, Vec3{12.5, 65.0, 8.5});
          world.addEntity(stand);
        }
        for (int i = 0; i < 2; ++i) {
          auto c = std::make_shared<FixtureCreeper>();
          c->setPos(12.4 + i * 0.2, 65.0, 8.5);
          world.addEntity(c);
        }
        // Track + Minecarts + Boat + Step-up slabs around z=12..14.
        for (int x = 6; x <= 10; ++x)
          world.setBlock({x, 65, 12}, defaultState("rail"), 0);
        world.spawnMinecart({7.5, 65.0625, 12.5});
        world.spawnMinecart({9.5, 65.0625, 12.5});
        auto boat = std::make_shared<Boat>(world, Vec3{12.5, 65.0, 12.5},
                                           "minecraft:oak_boat",
                                           "minecraft:oak_boat");
        world.addEntity(boat);
        world.setBlock({7, 65, 14}, defaultState("stone_slab").with("type", "bottom"), 0);
        world.setBlock({8, 65, 14}, defaultState("smooth_stone"), 0);
        std::cout << "ENTITY_FIXTURE creepers=" << entityCramCount
                  << " cage1=(4.5,65,8.5) cage2=(12.5,65,8.5) "
                  << "total_entities=" << world.entities.size() << std::endl;
      }
    }
    std::sort(options.chunks.begin(), options.chunks.end());
    options.chunks.erase(
        std::unique(options.chunks.begin(), options.chunks.end()),
        options.chunks.end());
    // The native protocol path uses published light rather than placeholder
    // brightness. Initial chunk sends wait asynchronously for the first complete
    // worker snapshot; no connection callback waits on the light worker.
    if (lightingDisabled) {
      // 无光世界：不创建 LightService，生成/存档/刻循环仍按无光照路径工作。
      std::cout << "LIGHTING disabled" << std::endl;
    } else if (worldSet) {
      worldSet->enableLighting(lightOptions);
    } else {
      world.enableLighting(lightOptions);
    }
    std::vector<ChunkTicketPos> prewarmTickets;
    if (worldSet && primaryTicketedLevel && primaryTicketedLevel->chunkManager &&
        primaryTicketedLevel->generator != nullptr &&
        (requestedSeed.has_value() ||
         !std::filesystem::exists(primaryTicketedLevel->regionDirectory) ||
         std::filesystem::is_empty(primaryTicketedLevel->regionDirectory))) {
      auto &mgr = *primaryTicketedLevel->chunkManager;
      World &pw = *primaryTicketedLevel->world;
      const int scx = static_cast<int>(std::floor(options.spawn.x)) >> 4;
      const int scz = static_cast<int>(std::floor(options.spawn.z)) >> 4;
      for (int dx = -1; dx <= 1; ++dx) {
        for (int dz = -1; dz <= 1; ++dz) {
          const ChunkTicketPos cp{scx + dx, scz + dz};
          if (!mgr.ticketSources().tickets().storage().hasForcedTicket(cp)) {
            (void)mgr.setForced(cp, true);
            prewarmTickets.push_back(cp);
          }
        }
      }
      const auto prewarmDeadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(30);
      while (std::chrono::steady_clock::now() < prewarmDeadline) {
        worldSet->pumpAll();
        pw.drainLightPublications();
        bool allLoaded = true;
        for (int dx = -1; dx <= 1 && allLoaded; ++dx)
          for (int dz = -1; dz <= 1 && allLoaded; ++dz)
            if (!pw.isChunkLoaded(scx + dx, scz + dz))
              allLoaded = false;
        if (allLoaded) {
          if (pw.lightService())
            pw.lightService()->flushAndWait();
          pw.drainLightPublications();
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      if (!explicitSpawn) {
        const int originX = (scx << 4) + 8;
        const int originZ = (scz << 4) + 8;
        int bestX = originX, bestZ = originZ;
        int bestY = 64;
        bool foundDry = false;
        for (int r = 0; r <= 7 && !foundDry; ++r) {
          for (int ox = -r; ox <= r && !foundDry; ++ox) {
            for (int oz = -r; oz <= r && !foundDry; ++oz) {
              if (std::max(std::abs(ox), std::abs(oz)) != r)
                continue;
              const int tx = originX + ox;
              const int tz = originZ + oz;
              auto *wc = pw.chunkMap().findWorldChunk(tx >> 4, tz >> 4);
              if (!wc)
                continue;
              const int topY =
                  wc->getHeight(HeightmapType::MotionBlocking, tx & 15, tz & 15);
              if (topY < pw.minY())
                continue;
              const BlockState ground = pw.getBlock({tx, topY, tz});
              if (fluidStateOf(ground).isEmpty() && !ground.isAir()) {
                int standY = topY + 1;
                while (standY + 1 < pw.maxY() &&
                       (!pw.getBlock({tx, standY, tz}).isAir() ||
                        !pw.getBlock({tx, standY + 1, tz}).isAir())) {
                  ++standY;
                }
                bestX = tx;
                bestZ = tz;
                bestY = standY;
                foundDry = true;
              }
            }
          }
        }
        if (foundDry) {
          options.spawn = {bestX + 0.5, static_cast<double>(bestY),
                           bestZ + 0.5};
        } else if (auto *wc = pw.chunkMap().findWorldChunk(scx, scz)) {
          const int topY = wc->getHeight(HeightmapType::WorldSurface, 8, 8);
          options.spawn = {originX + 0.5,
                           static_cast<double>(std::max(topY + 1, 64)),
                           originZ + 0.5};
        }
      }
      worldSet->setWorldSpawn(
          Pos{static_cast<int>(std::floor(options.spawn.x)),
              static_cast<int>(std::floor(options.spawn.y)),
              static_cast<int>(std::floor(options.spawn.z))},
          "minecraft:overworld");
      std::cout << "TICKETED_SPAWN x=" << options.spawn.x
                << " y=" << options.spawn.y << " z=" << options.spawn.z
                << " view_distance=" << options.viewDistance << std::endl;
    }
    SocketSystem socketSystem;
    Socket listener(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (listener.get() == invalidSocket)
      throw ProtocolError("socket failed");
#ifndef _WIN32
    {
      int reuse = 1;
      ::setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse,
                   sizeof(reuse));
    }
#endif
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, bindHost.c_str(), &address.sin_addr) != 1)
      throw ProtocolError("invalid --bind IPv4 address: " + bindHost);
    if (bind(listener.get(), reinterpret_cast<sockaddr *>(&address),
             sizeof(address)))
      throw ProtocolError("bind failed (port in use?)");
    if (listen(listener.get(), 8))
      throw ProtocolError("listen failed");
    nonblocking(listener.get());
    int addressSize = sizeof(address);
#ifdef _WIN32
    getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address),
                &addressSize);
#else
    socklen_t addressLength = addressSize;
    getsockname(listener.get(), reinterpret_cast<sockaddr *>(&address),
                &addressLength);
#endif
    std::cout << "LISTENING " << bindHost << ":" << ntohs(address.sin_port)
              << " protocol=775 allocator=" << TUFF_ALLOCATOR_NAME
              << " workers=1" << std::endl;
    const std::thread::id mainThreadId = std::this_thread::get_id();
    const auto assertMainThread = [&](const char *context) {
      if (std::this_thread::get_id() != mainThreadId) {
        std::fprintf(stderr, "FATAL: %s invoked off main/world thread\n", context);
        std::abort();
      }
    };
    std::vector<std::shared_ptr<Connection>> connections;
    TicketSourceManager ticketSources(
        std::clamp(options.ticketViewDistance,
                   TicketSourceManager::MinViewDistance,
                   TicketSourceManager::MaxViewDistance),
        simulationDistance);
    // Payloads/snapshots are collected on the main thread; framing, chunk
    // encoding and socket writes happen on the writer thread.
    NetworkWriter writer(options.unlimitedNetwork);
    writer.start();
    NetworkReader networkReader(data);
    const auto isConnectionActive = [](const Connection &c) noexcept {
      return !c.detached && c.session &&
             !c.transport->dead.load(std::memory_order_acquire);
    };
    struct PendingDisconnectSave {
      std::string uuidStr;
      std::shared_ptr<ServerPlayer> playerSnapshot;
      std::string dimensionId;
      bool respawnForced = false;
      std::optional<nbt::RootTag> existingDoc;
      std::optional<nbt::Tag> recipeBookNbt;
      PlayerAdvancements advancements;
      ServerStatsCounter stats;
      bool datSaved = false;
      bool advancementsSaved = false;
      bool statsSaved = false;
    };
    std::vector<PendingDisconnectSave> pendingDisconnectSaves;
    const auto syncUnreturnedMenuItemsIntoDoc = [](Connection &c) {
      if (!c.session)
        return;
      const std::vector<ItemStack> leftovers = c.session->unreturnedMenuItems();
      if (leftovers.empty()) {
        if (c.loadedPlayerDoc && c.loadedPlayerDoc->value.isCompound())
          c.loadedPlayerDoc->value.erase("tuff_unreturned_menu_items");
        return;
      }
      if (!c.loadedPlayerDoc || !c.loadedPlayerDoc->value.isCompound()) {
        c.loadedPlayerDoc = nbt::RootTag{"", nbt::Tag::makeCompound()};
      }
      std::vector<nbt::Tag> list;
      list.reserve(leftovers.size());
      for (const ItemStack &st : leftovers) {
        if (st.empty())
          continue;
        list.push_back(encodeItemStackNbt(st, true));
      }
      if (!list.empty()) {
        c.loadedPlayerDoc->value.put(
            "tuff_unreturned_menu_items",
            nbt::Tag::makeList(10, std::move(list)));
      }
    };
    const auto retryPendingDisconnectSaves = [&]() {
      if (readOnlyMode || pendingDisconnectSaves.empty())
        return;
      std::erase_if(pendingDisconnectSaves, [&](PendingDisconnectSave &pending) {
        if (!pending.datSaved && playerDataStorage && pending.playerSnapshot) {
          try {
            playerDataStorage->save(
                pending.uuidStr, *pending.playerSnapshot, pending.dimensionId,
                pending.respawnForced,
                pending.existingDoc ? &*pending.existingDoc : nullptr,
                pending.recipeBookNbt ? &*pending.recipeBookNbt : nullptr);
            pending.datSaved = true;
          } catch (const std::exception &err) {
            std::cerr << "PLAYERDATA_RETRY_SAVE_ERROR uuid=" << pending.uuidStr
                      << ": " << err.what() << std::endl;
          }
        }
        if (!pending.advancementsSaved) {
          if (ticketedWorldPath.empty()) {
            pending.advancementsSaved = true;
          } else {
            try {
              pending.advancements.saveToFile(
                  PlayerAdvancements::advancementFilePath(ticketedWorldPath,
                                                          pending.uuidStr));
              pending.advancementsSaved = true;
            } catch (const std::exception &err) {
              std::cerr << "PLAYER_ADVANCEMENTS_RETRY_SAVE_ERROR uuid="
                        << pending.uuidStr << ": " << err.what() << std::endl;
            }
          }
        }
        if (!pending.statsSaved) {
          if (ticketedWorldPath.empty()) {
            pending.statsSaved = true;
          } else {
            try {
              pending.stats.saveToFile(ServerStatsCounter::statsFilePath(
                  ticketedWorldPath, pending.uuidStr));
              pending.statsSaved = true;
            } catch (const std::exception &err) {
              std::cerr << "PLAYER_STATS_RETRY_SAVE_ERROR uuid="
                        << pending.uuidStr << ": " << err.what() << std::endl;
            }
          }
        }
        return pending.datSaved && pending.advancementsSaved &&
               pending.statsSaved;
      });
    };
    const auto saveConnectionPlayerData = [&](Connection &c,
                                              bool forDisconnect = false) {
      if (readOnlyMode || !playerDataStorage || !c.session ||
          !c.playerDataLoaded)
        return true;
      if (c.playerUuidStr.empty())
        c.playerUuidStr = PlayerListStore::formatUuid(c.session->uuid());
      if (c.playerUuidStr.empty())
        return true;
      auto player = c.session->playerEntity();
      if (!player)
        return true;
      bool saved = true;
      syncUnreturnedMenuItemsIntoDoc(c);

      std::optional<nbt::Tag> recipeBookNbt;
      try {
        recipeBookNbt = c.progression.saveRecipeBookNbt();
      } catch (const std::exception &err) {
        saved = false;
        std::cerr << "PLAYER_RECIPEBOOK_ENCODE_ERROR uuid=" << c.playerUuidStr
                  << ": " << err.what() << std::endl;
      }

      // 1. Persist player .dat (including embedded recipeBook) in its own try/catch
      //    so a .dat write error never blocks advancements or stats persistence
      //    (vanilla PlayerDataStorage.java:34, PlayerList.java:292).
      if (!forDisconnect || !c.playerDatSavedOnDisconnect_) {
        try {
          playerDataStorage->save(
              c.playerUuidStr, *player, c.session->currentDimensionId(),
              player->respawnForced,
              c.loadedPlayerDoc ? &*c.loadedPlayerDoc : nullptr,
              recipeBookNbt ? &*recipeBookNbt : nullptr);
          if (forDisconnect)
            c.playerDatSavedOnDisconnect_ = true;
        } catch (const std::exception &err) {
          saved = false;
          std::cerr << "PLAYERDATA_SAVE_ERROR uuid=" << c.playerUuidStr << ": "
                    << err.what() << std::endl;
        }
      }

      // 2. Persist advancements in its own try/catch.
      if (!forDisconnect || !c.advancementsSavedOnDisconnect_) {
        if (ticketedWorldPath.empty()) {
          if (forDisconnect)
            c.advancementsSavedOnDisconnect_ = true;
        } else {
          try {
            c.progression.advancements().saveToFile(
                PlayerAdvancements::advancementFilePath(ticketedWorldPath,
                                                        c.playerUuidStr));
            if (forDisconnect)
              c.advancementsSavedOnDisconnect_ = true;
          } catch (const std::exception &err) {
            saved = false;
            std::cerr << "PLAYER_ADVANCEMENTS_SAVE_ERROR uuid="
                      << c.playerUuidStr << ": " << err.what() << std::endl;
          }
        }
      }

      // 3. Persist stats in its own try/catch.
      if (!forDisconnect || !c.statsSavedOnDisconnect_) {
        if (ticketedWorldPath.empty()) {
          if (forDisconnect)
            c.statsSavedOnDisconnect_ = true;
        } else {
          try {
            c.progression.stats().saveToFile(ServerStatsCounter::statsFilePath(
                ticketedWorldPath, c.playerUuidStr));
            if (forDisconnect)
              c.statsSavedOnDisconnect_ = true;
          } catch (const std::exception &err) {
            saved = false;
            std::cerr << "PLAYER_STATS_SAVE_ERROR uuid=" << c.playerUuidStr
                      << ": " << err.what() << std::endl;
          }
        }
      }

      if (forDisconnect) {
        if (c.playerDatSavedOnDisconnect_ &&
            c.advancementsSavedOnDisconnect_ && c.statsSavedOnDisconnect_) {
          c.playerSavedOnDisconnect_ = true;
          std::erase_if(pendingDisconnectSaves,
                        [&](const PendingDisconnectSave &p) {
                          return p.uuidStr == c.playerUuidStr;
                        });
        } else {
          // Retain the live snapshot for any failed target so subsequent retry
          // barriers (detachConnection / autosave / shutdown) can finish it
          // even after playerEntity_ is detached from Session.
          std::erase_if(pendingDisconnectSaves,
                        [&](const PendingDisconnectSave &p) {
                          return p.uuidStr == c.playerUuidStr;
                        });
          PendingDisconnectSave snap;
          snap.uuidStr = c.playerUuidStr;
          snap.playerSnapshot = player;
          snap.dimensionId = c.session->currentDimensionId();
          snap.respawnForced = player->respawnForced;
          snap.existingDoc = c.loadedPlayerDoc;
          snap.recipeBookNbt = std::move(recipeBookNbt);
          snap.advancements = c.progression.advancements();
          snap.stats = c.progression.stats();
          snap.datSaved = c.playerDatSavedOnDisconnect_;
          snap.advancementsSaved = c.advancementsSavedOnDisconnect_;
          snap.statsSaved = c.statsSavedOnDisconnect_;
          pendingDisconnectSaves.push_back(std::move(snap));
        }
      }
      return saved;
    };
    const auto saveConnectionPlayerDataOnDisconnect = [&](Connection &c) {
      if (c.playerSavedOnDisconnect_)
        return;
      saveConnectionPlayerData(c, /*forDisconnect=*/true);
      if (!c.playerSavedOnDisconnect_)
        retryPendingDisconnectSaves();
    };
    const auto detachConnection = [&](Connection &c) {
      assertMainThread("detachConnection");
      if (c.detached)
        return;
      c.detached = true;
      c.visibleCustomBossBars.clear();
      if (c.session) {
        const auto pid = static_cast<std::uint64_t>(c.session->playerId());
        const bool wasBackpressure = c.session->closedByBackpressure();
        // Unified idempotent leave order (vanilla ServerGamePacketListenerImpl.onDisconnect
        // -> PlayerList.remove -> AbstractContainerMenu.removed):
        //   1. detachFromWorld() closes active menus + player inventory cursor/2x2 crafting
        //      while playerEntity_ is still valid and bound;
        //   2. onSessionLeave persists player data, advancements, stats, and recipe book
        //      independently (retaining failed targets for retry);
        //   3. detachFromWorld() detaches playerEntity_ and cleans up world tracking;
        //   4. ONLY AFTER saving & detaching: remove player tickets and reset session.
        c.session->detachFromWorld();
        saveConnectionPlayerDataOnDisconnect(c);
        retryPendingDisconnectSaves();
        if (wasBackpressure && c.transport)
          writer.recordBackpressureDisconnect(*c.transport);
        if (worldSet) {
          for (const auto &level : worldSet->levels())
            if (level->chunkManager)
              (void)level->chunkManager->removePlayer(pid);
        } else {
          (void)ticketSources.removePlayer(pid);
        }
        c.session.reset();
      }
    };
    struct ConnectionsDetachGuard {
      std::vector<std::shared_ptr<Connection>> &list;
      decltype(detachConnection) &detach;
      ~ConnectionsDetachGuard() {
        auto remaining = std::exchange(list, {});
        for (auto &c : remaining)
          if (c)
            detach(*c);
      }
    } connectionsGuard{connections, detachConnection};
    const auto flushConnection = [&](const std::shared_ptr<Connection> &c) {
      if (!c->session)
        return;
#ifdef TUFF_CARPET
      if (!c->session->closed() && c->session->phase() == Phase::Play)
        c->session->syncCarpetSettings(options.viewDistance, simulationDistance);
#endif
      if (c->session->closedByBackpressure()) {
        writer.recordBackpressureDisconnect(*c->transport);
        return;
      }
      if (c->session->hasPendingOutput())
        writer.submit(c->transport, c->session->takeOutputItems());
      if (c->session->closed())
        c->transport->closing.store(true, std::memory_order_release);
    };
    const auto sendProgressionFrames = [&](Connection &c,
                                           std::vector<Bytes> frames) {
      if (frames.empty() || !c.session || c.detached || c.session->closed() ||
          c.transport->dead.load(std::memory_order_acquire)) {
        return;
      }
      if (c.session->hasPendingOutput())
        writer.submit(c.transport, c.session->takeOutputItems());
      std::vector<OutPacket> outPackets;
      outPackets.reserve(frames.size());
      for (Bytes &frameBytes : frames) {
        if (frameBytes.empty())
          continue;
        OutPacket pkt{};
        pkt.bytes = std::move(frameBytes);
        pkt.packetId = -1;
        pkt.compressionThreshold = options.compressionThreshold;
        pkt.preframedBody = true;
        pkt.encrypted = options.onlineMode;
        outPackets.push_back(std::move(pkt));
      }
      if (!outPackets.empty())
        writer.submit(c.transport, std::move(outPackets));
    };
    const auto flushIfBurst = [&](const std::shared_ptr<Connection> &c) {
      if (!c->session)
        return;
      if (c->session->closedByBackpressure()) {
        writer.recordBackpressureDisconnect(*c->transport);
        return;
      }
      if (c->session->pendingOutputCount() >= 64 || c->session->closed()) {
        if (c->session->hasPendingOutput())
          writer.submit(c->transport, c->session->takeOutputItems());
        if (c->session->closed())
          c->transport->closing.store(true, std::memory_order_release);
      }
    };
    NetworkTeardownGuard teardown;
    std::size_t ticketedInstalls = 0;
    const auto bindDimensionObservers = [&](World &targetWorld,
                                            WorldChunkManager *manager) {
      teardown.track(&targetWorld, manager);
      World *wp = &targetWorld;
      if (manager) {
        manager->managedChunkInstalled = [&, wp](const ChunkTicketPos &p) {
          assertMainThread("managedChunkInstalled");
          ++ticketedInstalls;
          for (auto &c : connections)
            if (isConnectionActive(*c) && &c->session->world() == wp) {
              c->session->managedChunkResidency(p.x, p.z, true);
              flushIfBurst(c);
            }
        };
        manager->managedChunkRemoved = [&, wp](const ChunkTicketPos &p) {
          assertMainThread("managedChunkRemoved");
          for (auto &c : connections)
            if (isConnectionActive(*c) && &c->session->world() == wp)
              c->session->managedChunkResidency(p.x, p.z, false);
        };
      }
      targetWorld.observers().lightPublicationObserver =
          [&, wp](std::shared_ptr<const LightChunkSnapshot> snapshot) {
            assertMainThread("lightPublicationObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->lightPublished(snapshot);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().lightChunkLifecycleObserver = [&, wp](int x, int z,
                                                        bool loaded) {
        assertMainThread("lightChunkLifecycleObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->lightChunkLifecycle(x, z, loaded);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockUpdateObserver = [&, wp](Pos p, const BlockState &s,
                                                int) {
        assertMainThread("blockUpdateObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp)
            c->session->blockUpdate(p, s);
      };
      targetWorld.observers().blockEventObserver = [&, wp](const BlockEvent &e) {
        assertMainThread("blockEventObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->blockEvent(e);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockEntitySyncObserver = [&, wp](const BlockEntity &be) {
        assertMainThread("blockEntitySyncObserver");
        if (be.removed)
          return;
        const BlockEntityTypeDesc &desc = blockEntityTypeDesc(be.type);
        if (!desc.buildUpdateTag || desc.id.empty())
          return;
        const int typeId = data.registry.blockEntityTypeId(desc.id);
        if (typeId < 0)
          return;
        nbt::Tag tag = nbt::Tag::makeCompound();
        if (!desc.buildUpdateTag(be, tag))
          return;
        const Bytes networkNbt = encodeNetworkNbt(tag);
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->sendBlockEntityData(be.pos, typeId, networkNbt);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockUpdatesBroadcastObserver = [&, wp] {
        assertMainThread("blockUpdatesBroadcastObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->flushBlockUpdates();
            flushConnection(c);
          }
      };
      targetWorld.observers().entityTrackingBroadcastObserver = [&, wp] {
        assertMainThread("entityTrackingBroadcastObserver");
        std::vector<Session *> viewers;
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp &&
              c->session->phase() == Phase::Play)
            viewers.push_back(c->session.get());
        Session::broadcastEntities(viewers);
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp)
            flushConnection(c);
      };
      targetWorld.observers().findConnectedPlayer =
          [&](const auto &uuid) -> std::shared_ptr<Entity> {
        for (const auto &c : connections) {
          if (!isConnectionActive(*c) || !c->session || c->session->closed())
            continue;
          auto player = c->session->playerEntity();
          if (player && player->uuid == uuid)
            return player;
        }
        return {};
      };
      targetWorld.observers().entityAddedObserver = [&, wp](const Entity &entity) {
        assertMainThread("entityAddedObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->entityAdded(entity);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().entityRemovedObserver = [&, wp](int id) {
        assertMainThread("entityRemovedObserver");
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            c->session->entityRemoved(id);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().weatherEventObserver =
          [&, wp](std::uint8_t event, float param, bool dimensionOnly) {
            assertMainThread("weatherEventObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && (!dimensionOnly || &c->session->world() == wp)) {
                c->session->sendGameEvent(event, param);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().explosionObserver = [&, wp](Vec3 center, float radius,
                                              int blockCount) {
        assertMainThread("explosionObserver");
        const auto &hitPlayers = wp->lastExplosionResult().hitPlayers;
        for (auto &c : connections)
          if (isConnectionActive(*c) && &c->session->world() == wp) {
            std::optional<Vec3> kb;
            if (auto sp = c->session->playerEntity()) {
              for (const auto &hp : hitPlayers) {
                if (hp.entityId == sp->id) {
                  kb = hp.knockback;
                  break;
                }
              }
            }
            c->session->explosion(center, radius, blockCount, kb);
            flushIfBurst(c);
          }
      };
      targetWorld.observers().blockDestructionObserver =
          [&, wp](int breakerEntityId, Pos pos, int progress) {
            assertMainThread("blockDestructionObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendBlockDestruction(breakerEntityId, pos,
                                                 progress);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().levelEventObserver =
          [&, wp](const LevelEventBroadcast &event) {
            assertMainThread("levelEventObserver");
            for (auto &c : connections) {
              if (!isConnectionActive(*c))
                continue;
              const bool sameDimension = (&c->session->world() == wp);
              if (!event.globalEvent && !sameDimension)
                continue;
              c->session->levelEvent(event, sameDimension);
              flushIfBurst(c);
            }
          };
      targetWorld.observers().soundObserver =
          [&, wp](const SoundBroadcast &event) {
            assertMainThread("soundObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->playSound(event);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().soundEntityObserver =
          [&, wp](const EntitySoundBroadcast &event) {
            assertMainThread("soundEntityObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->playEntitySound(event);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().particleObserver =
          [&, wp](const ParticleBroadcast &event) {
            assertMainThread("particleObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendParticles(event);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().titleObserver =
          [&, wp](const TitleBroadcast &event) {
            assertMainThread("titleObserver");
            for (auto &c : connections) {
              if (!isConnectionActive(*c))
                continue;
              if (event.targetEntityId >= 0 &&
                  c->session->playerId() != event.targetEntityId)
                continue;
              if (event.targetEntityId < 0 && &c->session->world() != wp)
                continue;
              c->session->sendTitle(event);
              flushIfBurst(c);
            }
          };
      targetWorld.observers().systemChatObserver =
          [&, wp](const SystemChatBroadcast &event) {
            assertMainThread("systemChatObserver");
            for (auto &c : connections) {
              if (!isConnectionActive(*c))
                continue;
              if (event.targetEntityId >= 0 &&
                  c->session->playerId() != event.targetEntityId)
                continue;
              if (event.targetEntityId < 0 && &c->session->world() != wp)
                continue;
              c->session->sendSystemComponent(event.component, event.overlay);
              flushIfBurst(c);
            }
          };
      targetWorld.observers().fallingBlockLandObserver =
          [&, wp](int entityId, Pos pos, const BlockState &state) {
            assertMainThread("fallingBlockLandObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->fallingBlockLanded(entityId, pos, state);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityTakenObserver =
          [&, wp](int collectorId, int targetId, int amount) {
            assertMainThread("entityTakenObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendTakeItemEntity(collectorId, targetId, amount);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityEventObserver =
          [&, wp](int entityId, std::uint8_t eventId) {
            assertMainThread("entityEventObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendEntityEvent(entityId, eventId,
                                            EntityEventScope::TrackingAndSelf);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityEventTrackingOnlyObserver =
          [&, wp](int entityId, std::uint8_t eventId) {
            assertMainThread("entityEventTrackingOnlyObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendEntityEvent(entityId, eventId,
                                            EntityEventScope::TrackingOnly);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityEventSelfOnlyObserver =
          [&, wp](int entityId, std::uint8_t eventId) {
            assertMainThread("entityEventSelfOnlyObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendEntityEvent(entityId, eventId,
                                            EntityEventScope::SelfOnly);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().hurtAnimationObserver =
          [&, wp](int entityId, float hurtDir) {
            assertMainThread("hurtAnimationObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendHurtAnimation(entityId, hurtDir);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().entityAnimateObserver =
          [&, wp](int entityId, std::uint8_t action) {
            assertMainThread("entityAnimateObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendAnimate(entityId, action);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().worldBorderObserver =
          [&, wp](const WorldBorder &border) {
            assertMainThread("worldBorderObserver");
            const Bytes frameBytes = encodeInitializeBorder(border, data);
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendSyncedPacket(frameBytes);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().scoreboardObserver =
          [&, wp](std::string_view, std::string_view) {
            assertMainThread("scoreboardObserver");
            const auto frames = encodeFullScoreboardSync(wp->scoreboard(), data);
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                for (const Bytes &frameBytes : frames)
                  c->session->sendSyncedPacket(frameBytes);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().bossBarObserver =
          [&, wp](const CustomBossBar &bar, std::uint8_t op) {
            assertMainThread("bossBarObserver");
            const Uuid barUuid = uuidFromWords(bar.uuidWords);
            Bytes addFrame;
            Bytes removeFrame;
            Bytes updateFrame;
            auto getAddFrame = [&]() -> const Bytes & {
              if (addFrame.empty())
                addFrame = encodeBossEventAdd(bar, data);
              return addFrame;
            };
            auto getRemoveFrame = [&]() -> const Bytes & {
              if (removeFrame.empty())
                removeFrame = encodeBossEventRemove(barUuid, data);
              return removeFrame;
            };
            auto getUpdateFrame = [&]() -> const Bytes & {
              if (updateFrame.empty()) {
                switch (static_cast<BossEventOperation>(op)) {
                case BossEventOperation::UpdateProgress:
                  updateFrame = encodeBossEventUpdateProgress(
                      barUuid, bar.progress(), data);
                  break;
                case BossEventOperation::UpdateName:
                  updateFrame = encodeBossEventUpdateName(
                      barUuid,
                      bar.name.isEnd() ? nbt::Tag::makeString(bar.displayText)
                                       : bar.name,
                      data);
                  break;
                case BossEventOperation::UpdateStyle:
                  updateFrame = encodeBossEventUpdateStyle(
                      barUuid, bar.color, bar.overlay, data);
                  break;
                case BossEventOperation::UpdateProperties:
                  updateFrame = encodeBossEventUpdateProperties(
                      barUuid, bar.darkenScreen, bar.playMusic,
                      bar.createWorldFog, data);
                  break;
                default:
                  break;
                }
              }
              return updateFrame;
            };
            // Matches Java 26.1 ServerBossEvent (93-112, 127-139) + CustomBossEvent (127-186):
            // diff each Play-phase viewer's membership/visibility so non-members
            // never receive Add/updates and removed/hidden members receive Remove.
            for (auto &c : connections) {
              if (!c || !isConnectionActive(*c) || c->session->closed() ||
                  c->session->phase() != Phase::Play ||
                  &c->session->world() != wp) {
                continue;
              }
              std::optional<std::array<std::int32_t, 4>> playerUuidWords;
              if (auto pe = c->session->playerEntity();
                  pe && (pe->uuid[0] != 0 || pe->uuid[1] != 0 ||
                         pe->uuid[2] != 0 || pe->uuid[3] != 0)) {
                playerUuidWords = pe->uuid;
              } else {
                const Uuid &u = c->session->uuid();
                bool nonZero = false;
                for (std::uint8_t b : u) {
                  if (b != 0) {
                    nonZero = true;
                    break;
                  }
                }
                if (nonZero) {
                  std::array<std::int32_t, 4> words{};
                  for (std::size_t i = 0; i < 4; ++i) {
                    const std::uint32_t w =
                        (static_cast<std::uint32_t>(u[i * 4 + 0]) << 24) |
                        (static_cast<std::uint32_t>(u[i * 4 + 1]) << 16) |
                        (static_cast<std::uint32_t>(u[i * 4 + 2]) << 8) |
                        static_cast<std::uint32_t>(u[i * 4 + 3]);
                    words[i] = static_cast<std::int32_t>(w);
                  }
                  playerUuidWords = words;
                }
              }
              const bool currentlySeeing =
                  c->visibleCustomBossBars.contains(bar.uuidWords);
              const bool shouldSee = (op != 1) && bar.visible &&
                                     playerUuidWords.has_value() &&
                                     bar.hasPlayerUuid(*playerUuidWords);
              if (shouldSee && !currentlySeeing) {
                c->session->sendBossEventRaw(getAddFrame());
                c->visibleCustomBossBars.insert(bar.uuidWords);
                flushIfBurst(c);
              } else if (!shouldSee && currentlySeeing) {
                c->session->sendBossEventRaw(getRemoveFrame());
                c->visibleCustomBossBars.erase(bar.uuidWords);
                flushIfBurst(c);
              } else if (shouldSee && currentlySeeing && op >= 2 && op <= 5) {
                const Bytes &frame = getUpdateFrame();
                if (!frame.empty()) {
                  c->session->sendBossEventRaw(frame);
                  flushIfBurst(c);
                }
              }
            }
          };
      targetWorld.observers().entityLeashObserver =
          [&, wp](int leasheeId, int holderId) {
            assertMainThread("entityLeashObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendSetEntityLink(leasheeId, holderId);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().damageEventObserver =
          [&, wp](int entityId, const DamageSource &source) {
            assertMainThread("damageEventObserver");
            for (auto &c : connections)
              if (isConnectionActive(*c) && &c->session->world() == wp) {
                c->session->sendDamageEvent(entityId, source);
                flushIfBurst(c);
              }
          };
      targetWorld.observers().summonedEntityObserver =
          [&, wp](const std::array<std::int32_t, 4> &playerUuid,
                  std::string_view entityTypeId) {
            assertMainThread("summonedEntityObserver");
            const Uuid targetUuid = uuidFromWords(playerUuid);
            for (auto &c : connections) {
              if (!c || !isConnectionActive(*c) || c->session->closed() ||
                  &c->session->world() != wp)
                continue;
              auto pe = c->session->playerEntity();
              const bool uuidMatches = (pe && pe->uuid == playerUuid) ||
                                       (c->session->uuid() == targetUuid);
              if (!uuidMatches)
                continue;
              if (SessionProgression *prog = c->session->progression()) {
                prog->onSummonedEntity(entityTypeId, &wp->tagBundle());
              }
              break;
            }
          };
      targetWorld.observers().curedZombieVillagerObserver =
          [&, wp](const std::array<std::int32_t, 4> &playerUuid,
                  std::string_view zombieTypeId,
                  std::string_view villagerTypeId) {
            assertMainThread("curedZombieVillagerObserver");
            const Uuid targetUuid = uuidFromWords(playerUuid);
            // Matches Java 26.1 ZombieVillager.finishConversion (ZombieVillager.java:263-267):
            // level.getPlayerByUUID(conversionStarter) only awards players in the
            // same dimension as the conversion.
            for (auto &c : connections) {
              if (!c || !isConnectionActive(*c) || c->session->closed() ||
                  &c->session->world() != wp)
                continue;
              auto pe = c->session->playerEntity();
              const bool uuidMatches = (pe && pe->uuid == playerUuid) ||
                                       (c->session->uuid() == targetUuid);
              if (!uuidMatches)
                continue;
              if (SessionProgression *prog = c->session->progression()) {
                prog->onCuredZombieVillager(zombieTypeId, villagerTypeId,
                                            &wp->tagBundle());
              }
              break;
            }
          };
      if (!worldSet) {
        targetWorld.observers().nightSkippedObserver = [&, wp]() {
          assertMainThread("nightSkippedObserver");
          const DimensionTypeSpec &dim = wp->dimension();
          if (!dim.hasSkyLight || dim.hasFixedTime)
            return;
          if (wp->rules.advanceTime) {
            const std::int64_t current = wp->dayTime();
            const std::int64_t from = ((current % 24000) + 24000) % 24000;
            const std::int64_t nextMorning = static_cast<std::int64_t>(
                static_cast<std::uint64_t>(current) +
                static_cast<std::uint64_t>(24000 - from));
            wp->setDayTime(nextMorning);
            wp->updateSkyBrightness();
            for (auto &c : connections) {
              if (isConnectionActive(*c) && !c->session->closed()) {
                c->session->sendSetTime();
                flushConnection(c);
              }
            }
          }
          if (wp->rules.advanceWeather && wp->isRaining()) {
            wp->resetWeatherCycle();
          }
        };
      }
    };
    const auto providesPlayerTicket = []([[maybe_unused]] int mode) {
#ifdef TUFF_CARPET
      return mode != 1 || carpet::creativePlayersLoadChunks;
#else
      return true;
#endif
    };
    const auto sessionIsSpectator = [](const net::Session &session) -> bool {
      if (auto pe = session.playerEntity())
        return pe->isSpectator() || session.gameMode() == 3;
      return session.gameMode() == 3;
    };
    if (worldSet) {
      teardown.trackWorldSet(&*worldSet);
      for (const auto &level : worldSet->levels())
        bindDimensionObservers(*level->world, level->chunkManager.get());
      worldSet->setWorldClockChangedHandler([&](BuiltinWorldClock clock) {
        assertMainThread("worldClockChangedHandler");
        for (auto &c : connections) {
          if (isConnectionActive(*c) && !c->session->closed()) {
            c->session->sendWorldClockUpdate(clock);
            flushConnection(c);
          }
        }
      });
      worldSet->setPlayerPortalTransferHandler(
          [&](const PlayerPortalTransferRequest &req) -> bool {
            if (!req.playerEntity)
              return false;
            std::shared_ptr<Connection> owner;
            for (auto &c : connections) {
              if (isConnectionActive(*c) && !c->session->closed() &&
                  c->session->playerEntity().get() == req.playerEntity.get()) {
                owner = c;
                break;
              }
            }
            if (!owner)
              return false;
            DimensionLevel *targetLevel =
                worldSet->find(req.transition.targetDimensionId);
            if (!targetLevel || !targetLevel->world)
              return false;

            const float rawYaw = req.transition.absoluteYaw.value_or(
                req.playerEntity->yaw + req.transition.yawDelta);
            const float newYaw = std::fmod(rawYaw, 360.0f);
            const float clampedPitch = std::clamp(
                req.transition.absolutePitch.value_or(req.playerEntity->pitch),
                -90.0f, 90.0f);

            const auto pid =
                static_cast<std::uint64_t>(owner->session->playerId());
            const bool spectator = sessionIsSpectator(*owner->session);
            if (&req.sourceWorld == &req.targetWorld) {
              if (req.targetChunkManager) {
                const Pos ticketBlockPos = req.transition.exitPortalPos;
                req.targetChunkManager->addPortalTicket(
                    ChunkTicketPos{ticketBlockPos.x >> 4, ticketBlockPos.z >> 4},
                    PortalForcer::kTicketRadius);
                const ChunkTicketPos targetCenter{
                    static_cast<int>(std::floor(req.transition.position.x)) >> 4,
                    static_cast<int>(std::floor(req.transition.position.z)) >> 4};
                (void)req.targetChunkManager->setPlayer(pid, providesPlayerTicket(owner->session->gameMode()), targetCenter,
                                                        spectator);
                (void)req.targetChunkManager->pump();
              }
              owner->session->teleportPlayer(req.transition.position, newYaw,
                                             clampedPitch);
              if (auto pe = owner->session->playerEntity()) {
                pe->setDeltaMovement(req.transition.deltaMovement);
                ++pe->motionRevision;
              }
              flushConnection(owner);
              return true;
            }

            if (req.sourceChunkManager)
              (void)req.sourceChunkManager->removePlayer(pid);
            if (req.targetChunkManager) {
              const Pos ticketBlockPos =
                  req.transition.createdPortal
                      ? Pos{static_cast<int>(
                                std::floor(req.transition.position.x)),
                            static_cast<int>(
                                std::floor(req.transition.position.y)),
                            static_cast<int>(
                                std::floor(req.transition.position.z))}
                      : req.transition.exitPortalPos;
              if (req.transition.addPortalTicket)
                req.targetChunkManager->addPortalTicket(
                    ChunkTicketPos{ticketBlockPos.x >> 4, ticketBlockPos.z >> 4},
                    PortalForcer::kTicketRadius);
              const ChunkTicketPos targetCenter{
                  static_cast<int>(std::floor(req.transition.position.x)) >> 4,
                  static_cast<int>(std::floor(req.transition.position.z)) >> 4};
              (void)req.targetChunkManager->setPlayer(pid, providesPlayerTicket(owner->session->gameMode()), targetCenter,
                                                      spectator);
              (void)req.targetChunkManager->pump();
              auto *targetMgr = req.targetChunkManager;
              owner->session->setManagedResidencyProvider(
                  [targetMgr](int x, int z) {
                    return targetMgr->isManaged({x, z});
                  },
                  [targetMgr]() { return targetMgr->managedChunks(); },
                  /*syncImmediately=*/false);
            } else {
              owner->session->setManagedResidencyProvider(
                  {}, {}, /*syncImmediately=*/false);
            }

            owner->session->switchDimension(
                *targetLevel->world, targetLevel->stem, req.transition.position,
                newYaw, clampedPitch, req.transition.deltaMovement);
            if (req.transition.showEndCredits)
              owner->session->sendGameEvent(4, 0.0f); // WIN_GAME
            flushConnection(owner);
            return true;
          });
    } else {
      bindDimensionObservers(world, nullptr);
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    // MinecraftServer's Brigadier-style command dispatcher and tick rate manager.
    command::Dispatcher commands;
    command::registerVanillaCommands(commands);
    TickRateManager tickRate;
    if (loadedProps) {
      if (worldSet)
        worldSet->setDifficulty(loadedProps->difficulty);
      else
        world.setDifficulty(loadedProps->difficulty);
    }
    command::Context commandContext;
    commandContext.ticks = &tickRate;
    commandContext.world = &world;
    commandContext.worlds = worldSet ? &*worldSet : nullptr;
    commandContext.worldSeed = worldSet ? worldSet->metadata().seed : 0;
    commandContext.createLocalMenu = &tuff::net::createLocalMenu;
    commandContext.spawnProtected = [&playerListStore, spawnProtection](const World &w, Pos p) {
      return !playerListStore.ops().empty() &&
             withinSpawnProtection(w, w.dimensionId(), p, spawnProtection);
    };
    commandContext.chunkManagerForWorld = [&](World *w) -> WorldChunkManager * {
      if (!worldSet || !w)
        return nullptr;
      for (const auto &level : worldSet->levels()) {
        if (level && level->world.get() == w)
          return level->chunkManager.get();
      }
      return nullptr;
    };
#ifdef TUFF_CARPET
    // The binding is destroyed before World teardown. Flush explicitly below
    // while menus, chunk managers and world observers are still available.
    carpet::FakePlayerPersistence fakeInventories(ticketedWorldPath, readOnlyMode);
    carpet::loadSettings(worldSet ? worldSet->worldDir() : std::filesystem::path{},
                         commandContext, readOnlyMode);
    const int startupView = options.viewDistance;
    const int startupTickets = options.ticketViewDistance;
    const int startupSimulation = simulationDistance;
    auto applyCarpetDistances = [&] {
      const int view = carpet::viewDistance >= 2 ? carpet::viewDistance : startupView;
      const int tickets = carpet::viewDistance >= 2 ? carpet::viewDistance : startupTickets;
      const int sim = carpet::simulationDistance >= 2 ? carpet::simulationDistance : startupSimulation;
      if (options.viewDistance == view && options.ticketViewDistance == tickets &&
          simulationDistance == sim)
        return;
      auto resize = [&](auto &manager) {
        if (options.ticketViewDistance != tickets)
          (void)manager.setViewDistance(tickets);
        if (simulationDistance != sim)
          (void)manager.setSimulationDistance(sim);
      };
      if (worldSet) {
        for (auto &level : worldSet->levels())
          if (level->chunkManager)
            resize(*level->chunkManager);
      } else {
        resize(ticketSources);
      }
      options.viewDistance = view;
      options.ticketViewDistance = tickets;
      simulationDistance = sim;
    };
    applyCarpetDistances();
#endif
    ScopedCommandBlockBinding commandBlockBinding(commands, commandContext,
                                                  enableCommandBlock);
    bool metadataDirty = false;
    bool gameRulesDirty = false;
    bool initialRain = false;
    bool initialThunder = false;
    int initialClearWeatherTime = 0;
    int initialRainTime = 0;
    int initialThunderTime = 0;
    Difficulty initialDifficulty = Difficulty::Normal;
    if (worldSet) {
      initialDifficulty = worldSet->metadata().difficulty;
      const auto &w = worldSet->sharedWeather();
      initialClearWeatherTime = w.clearWeatherTime;
      initialRainTime = w.rainTime;
      initialThunderTime = w.thunderTime;
      initialRain = w.raining;
      initialThunder = w.thundering;
    }
    world.commandBlockExecutor = &executeCommandBlockCommand;
    if (worldSet) {
      for (const auto &level : worldSet->levels()) {
        if (level && level->world)
          level->world->commandBlockExecutor = &executeCommandBlockCommand;
      }
    }
    commandContext.teleportEntity = [&](Entity &entity, World &targetWorld,
                                        Vec3 pos, float yaw, float pitch,
                                        command::SwizzleMask relativeDelta) {
      // Relative.DELTA_X/Y/Z occupy bits 5..7 in the player position packet.
      const int deltaFlags = relativeDelta.mask << 5;
      std::shared_ptr<Connection> owner;
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed() &&
            c->session->playerEntity().get() == &entity) {
          owner = c;
          break;
        }
      }
      if (owner) {
        if (&owner->session->world() != &targetWorld && worldSet) {
          DimensionLevel *targetLevel = nullptr;
          DimensionLevel *sourceLevel = nullptr;
          for (const auto &level : worldSet->levels()) {
            if (!level || !level->world)
              continue;
            if (level->world.get() == &targetWorld)
              targetLevel = level.get();
            if (level->world.get() == &owner->session->world())
              sourceLevel = level.get();
          }
          if (targetLevel) {
            const auto pid =
                static_cast<std::uint64_t>(owner->session->playerId());
            if (sourceLevel && sourceLevel->chunkManager)
              (void)sourceLevel->chunkManager->removePlayer(pid);
            if (targetLevel->chunkManager) {
              const ChunkTicketPos targetCenter{
                  static_cast<int>(std::floor(pos.x)) >> 4,
                  static_cast<int>(std::floor(pos.z)) >> 4};
              (void)targetLevel->chunkManager->setPlayer(
                  pid, providesPlayerTicket(owner->session->gameMode()), targetCenter,
                  sessionIsSpectator(*owner->session));
              (void)targetLevel->chunkManager->pump();
              auto *targetMgr = targetLevel->chunkManager.get();
              owner->session->setManagedResidencyProvider(
                  [targetMgr](int x, int z) {
                    return targetMgr->isManaged({x, z});
                  },
                  [targetMgr]() { return targetMgr->managedChunks(); },
                  /*syncImmediately=*/false);
            } else {
              owner->session->setManagedResidencyProvider(
                  {}, {}, /*syncImmediately=*/false);
            }
            owner->session->switchDimension(*targetLevel->world,
                                            targetLevel->stem, pos, yaw, pitch,
                                            entity.deltaMovement, deltaFlags);
            flushConnection(owner);
            return;
          }
        }
        owner->session->teleportPlayer(pos, yaw, pitch, deltaFlags);
        flushConnection(owner);
        return;
      }
      World *sourceWorld = nullptr;
      std::shared_ptr<Entity> owned;
      auto findOwnedIn = [&](World &candidate) -> bool {
        auto ent = candidate.entitySectionManager().findById(entity.id);
        if (ent.get() == &entity) {
          sourceWorld = &candidate;
          owned = std::move(ent);
          return true;
        }
        return false;
      };
      if (worldSet) {
        for (const auto &level : worldSet->levels()) {
          if (level && level->world && findOwnedIn(*level->world))
            break;
        }
      } else {
        (void)findOwnedIn(world);
      }
      if (sourceWorld && sourceWorld != &targetWorld && owned) {
        prepareEntityDimensionTransfer(*sourceWorld, *owned);
        if (sourceWorld->detachEntityForDimensionTransfer(owned))
          targetWorld.addEntity(std::move(owned));
      }
      const Vec3 previousPosition = entity.position;
      entity.setPos(pos);
      entity.yaw = yaw;
      entity.pitch = pitch;
      entity.setYHeadRot(yaw);
      entity.setOldPosAndRot();
      targetWorld.synchronizeEntityAfterMove(entity, previousPosition);
      if (auto *item = dynamic_cast<ItemEntity *>(&entity))
        item->afterTeleport(targetWorld);
    };
    commandContext.broadcastChat = [&](std::string_view message) {
      if (consoleEnabled)
        std::cout << message << std::endl;
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed() &&
            c->session->phase() == Phase::Play) {
          c->session->sendSystemChat(message);
          flushConnection(c);
        }
      }
    };
    commandContext.setDefaultGameMode = [&](int mode) {
      if (mode >= 0 && mode <= 3)
        defaultGameMode = mode;
    };
    commandContext.getDefaultGameMode = [&]() { return defaultGameMode; };
    commandContext.setWorldSpawnEx = [&](Pos pos, std::string_view dimensionId,
                                         float yaw, float pitch) {
      const std::string dimId = dimensionId.empty()
                                    ? std::string("minecraft:overworld")
                                    : std::string(dimensionId);
      options.spawn = {static_cast<double>(pos.x) + 0.5,
                       static_cast<double>(pos.y),
                       static_cast<double>(pos.z) + 0.5};
      if (worldSet) {
        setWorldMetadataSpawn(worldSet->metadata(), pos, dimId, yaw, pitch);
        for (const auto &level : worldSet->levels()) {
          if (level && level->world) {
            level->world->setWorldSpawn(pos);
            level->world->setWorldSpawnDimension(dimId);
            level->world->setWorldSpawnRotation(yaw, pitch);
          }
        }
        metadataDirty = true;
      } else {
        world.setWorldSpawn(pos);
        world.setWorldSpawnDimension(dimId);
        world.setWorldSpawnRotation(yaw, pitch);
      }
    };
    commandContext.setWorldSpawn = [&](Pos pos, float angle) {
      commandContext.setWorldSpawnEx(pos, "minecraft:overworld", angle, 0.0f);
    };
    commandContext.weatherChanged = [&](int clearTime, int rainTime,
                                        bool isRaining, bool isThundering) {
      if (worldSet) {
        worldSet->setWeatherParameters(clearTime, rainTime, isRaining,
                                       isThundering);
        metadataDirty = true;
      } else {
        world.setWeatherParameters(clearTime, rainTime, isRaining,
                                   isThundering);
      }
    };
    commandContext.difficultyChanged = [&](Difficulty d) {
      if (worldSet) {
        worldSet->setDifficulty(d);
        metadataDirty = true;
      } else {
        world.setDifficulty(d);
      }
      const bool locked = worldSet ? worldSet->metadata().difficultyLocked : false;
      for (auto &c : connections)
        if (isConnectionActive(*c) && !c->session->closed()) {
          c->session->sendDifficulty(d, locked);
          flushConnection(c);
        }
    };
    commandContext.setPlayerGameMode = [&](std::string_view target,
                                           int mode) -> int {
      int updated = 0;
      for (auto &c : connections) {
        if (!isConnectionActive(*c) || c->session->closed() ||
            c->session->phase() != Phase::Play)
          continue;
        if (c->session->username() == target) {
          c->session->setGameMode(mode);
          const auto pid = static_cast<std::uint64_t>(c->session->playerId());
          const auto position = c->session->playerPosition();
          const ChunkTicketPos center{
              static_cast<int>(std::floor(position.x)) >> 4,
              static_cast<int>(std::floor(position.z)) >> 4};
          const bool spectator = sessionIsSpectator(*c->session);
          if (worldSet) {
            for (const auto &level : worldSet->levels()) {
              if (!level || !level->chunkManager)
                continue;
              if (level->world.get() == &c->session->world())
                (void)level->chunkManager->setPlayer(pid, providesPlayerTicket(mode), center,
                                                     spectator);
            }
          } else {
            const bool active = providesPlayerTicket(mode) &&
                !(spectator && !world.rules.spectatorsGenerateChunks);
            (void)ticketSources.setPlayer(pid, active, center);
          }
          flushConnection(c);
          ++updated;
        }
      }
      return updated;
    };
    bool lastReducedDebugInfo =
        worldSet ? worldSet->metadata().gameRules.reducedDebugInfo
                 : world.rules.reducedDebugInfo;
    const auto broadcastReducedDebugInfoIfChanged = [&](bool current) {
      if (current == lastReducedDebugInfo)
        return;
      lastReducedDebugInfo = current;
      for (auto &c : connections)
        if (isConnectionActive(*c) && !c->session->closed()) {
          c->session->sendReducedDebugInfo(current);
          flushConnection(c);
        }
    };
    if (worldSet) {
      commandContext.worldClocks = &worldSet->metadata().worldClocks;
      commandContext.gameRules = &worldSet->metadata().gameRules;
      commandContext.worldClockChanged = [&](BuiltinWorldClock clock) {
        worldSet->syncSkyDarken();
        for (auto &c : connections)
          if (isConnectionActive(*c) && !c->session->closed()) {
            c->session->sendWorldClockUpdate(clock);
            flushConnection(c);
          }
      };
      auto bindWorldClockChangedById = [&](auto &ctx) {
        if constexpr (requires { ctx.worldClockChangedById; }) {
          ctx.worldClockChangedById = [&](std::string_view clockId) {
            worldSet->syncSkyDarken();
            for (auto &c : connections)
              if (isConnectionActive(*c) && !c->session->closed()) {
                c->session->sendWorldClockUpdate(clockId);
                flushConnection(c);
              }
          };
        }
      };
      bindWorldClockChangedById(commandContext);
      commandContext.gameRulesChanged = [&]() {
        gameRulesDirty = true;
        const auto &rules = worldSet->metadata().gameRules;
        for (const auto &level : worldSet->levels()) {
          if (!level || !level->world)
            continue;
          level->world->applyGameRules(rules);
          if (level->generator) {
            auto ctx = level->generator->spawnContext();
            ctx.spawnMobs = rules.spawnMobs;
            level->generator->setSpawnContext(ctx);
          }
        }
        for (auto &c : connections)
          if (isConnectionActive(*c) && !c->session->closed()) {
            c->session->setWorldClockSource(worldSet->metadata().worldClocks,
                                            rules.advanceTime);
            flushConnection(c);
          }
        broadcastReducedDebugInfoIfChanged(rules.reducedDebugInfo);
      };
    } else {
      commandContext.gameRules = &world.rules;
      commandContext.gameRulesChanged = [&]() {
        broadcastReducedDebugInfoIfChanged(world.rules.reducedDebugInfo);
      };
    }
    DataPackState serverDataPacks;
    std::map<std::string, std::filesystem::path> packPathsById;
    const std::filesystem::path datapacksDir =
        !ticketedWorldPath.empty()
            ? (ticketedWorldPath / "datapacks")
            : (!worldPath.empty() ? (worldPath / "datapacks")
                                  : std::filesystem::path{});
    {
      if (safeMode) {
        serverDataPacks.enabledPacks = {"vanilla"};
        serverDataPacks.disabledPacks.clear();
      } else if (worldSet && worldSet->overworld() &&
                 worldSet->overworld()->world) {
        serverDataPacks.enabledPacks =
            worldSet->overworld()->world->dataPacks().enabledPacks;
        serverDataPacks.disabledPacks =
            worldSet->overworld()->world->dataPacks().disabledPacks;
      }
      if (serverDataPacks.enabledPacks.empty())
        serverDataPacks.enabledPacks.push_back("vanilla");
      if (!safeMode) {
        for (const auto &p : blockTagPacks) {
          const std::u8string u8Name = p.filename().u8string();
          const std::string packId =
              "file/" + std::string(reinterpret_cast<const char *>(u8Name.data()),
                                    u8Name.size());
          packPathsById[packId] = p;
          if (!serverDataPacks.isEnabled(packId))
            serverDataPacks.enabledPacks.push_back(packId);
        }
      }
      if (worldSet && !safeMode) {
        const nbt::Tag *dataTag = worldSet->metadata().levelRoot.value.get("Data");
        const nbt::Tag *dpTag =
            (dataTag && dataTag->isCompound()) ? dataTag->get("DataPacks") : nullptr;
        const auto collectDisabledFromList = [&](const nbt::Tag *listTag) {
          if (!listTag || !listTag->isList())
            return;
          for (const nbt::Tag &entry : listTag->asList()) {
            if (!entry.isString())
              continue;
            const std::string id(entry.asStringView());
            if (id == "vanilla")
              continue;
            if (!serverDataPacks.isEnabled(id) &&
                !serverDataPacks.isDisabled(id)) {
              serverDataPacks.disabledPacks.push_back(id);
            }
          }
        };
        collectDisabledFromList(
            (dpTag && dpTag->isCompound()) ? dpTag->get("Disabled") : nullptr);
      }
      std::vector<std::string> safeModeDiscoveredIds;
      if (!datapacksDir.empty() && std::filesystem::is_directory(datapacksDir)) {
        std::vector<std::pair<std::string, std::filesystem::path>> discovered;
        std::error_code ec;
        for (const auto &entry :
             std::filesystem::directory_iterator(datapacksDir, ec)) {
          if (ec)
            break;
          if (!isEligibleWorldDataPackPath(entry.path()))
            continue;
          const std::u8string u8Name = entry.path().filename().u8string();
          const std::string id =
              "file/" + std::string(reinterpret_cast<const char *>(u8Name.data()),
                                    u8Name.size());
          discovered.emplace_back(id, entry.path());
        }
        std::sort(discovered.begin(), discovered.end(),
                  [](const auto &a, const auto &b) { return a.first < b.first; });
        for (const auto &[id, path] : discovered) {
          packPathsById[id] = path;
          if (safeMode) {
            safeModeDiscoveredIds.push_back(id);
          } else if (!serverDataPacks.isEnabled(id) &&
                     !serverDataPacks.isDisabled(id)) {
            serverDataPacks.disabledPacks.push_back(id);
          }
        }
      }
      if (safeMode) {
        // Matches 26.1 MinecraftServer.configurePackRepository(safeMode=true):
        // select {"vanilla"} with an EMPTY disabled list so saving level.dat in
        // safe mode does not permanently disable previously enabled datapacks.
        serverDataPacks.configureSafeMode(safeModeDiscoveredIds);
      }
      serverDataPacks.discoverPacks = [&, datapacksDir]() {
        std::vector<std::string> found;
        if (datapacksDir.empty() ||
            !std::filesystem::is_directory(datapacksDir)) {
          return found;
        }
        std::error_code ec;
        for (const auto &entry :
             std::filesystem::directory_iterator(datapacksDir, ec)) {
          if (ec)
            break;
          if (!isEligibleWorldDataPackPath(entry.path()))
            continue;
          const std::u8string u8Name = entry.path().filename().u8string();
          const std::string id =
              "file/" + std::string(reinterpret_cast<const char *>(u8Name.data()),
                                    u8Name.size());
          packPathsById[id] = entry.path();
          found.push_back(id);
        }
        std::sort(found.begin(), found.end());
        return found;
      };
      if (worldSet && !readOnlyMode) {
        writeDataPacksToLevelRoot(worldSet->metadata().levelRoot,
                                  serverDataPacks.enabledPacks,
                                  serverDataPacks.disabledPacks);
      }
    }
    AdvancementRegistry serverAdvancements =
        AdvancementRegistry::createBuiltinVanilla();
    RecipeDisplayCatalog serverRecipeCatalog =
        RecipeDisplayCatalog::defaultCatalog();
    command::StopwatchStore serverStopwatches;
    int playerIdleTimeoutMinutes = 0;
    if (loadedProps) {
      if (auto it = loadedProps->extraProperties.find("player-idle-timeout");
          it != loadedProps->extraProperties.end() && !it->second.empty()) {
        try {
          playerIdleTimeoutMinutes = std::max(0, std::stoi(it->second));
        } catch (...) {
        }
      }
    }
    const auto allRuntimeWorlds = [&]() -> std::vector<World *> {
      std::vector<World *> out;
      if (worldSet) {
        for (const auto &level : worldSet->levels()) {
          if (level && level->world)
            out.push_back(level->world.get());
        }
      } else {
        out.push_back(&world);
      }
      return out;
    };
    const auto showAdvancementsRule = [&]() -> bool {
      return worldSet ? worldSet->metadata().gameRules.showAdvancementMessages
                      : world.rules.showAdvancementMessages;
    };
    auto reloadDataPacksFn = [&](const std::vector<std::string> &enabledIds,
                                 std::string *outError) -> bool {
      std::vector<std::filesystem::path> activePaths;
      for (const std::string &id : enabledIds) {
        if (id == "vanilla")
          continue;
        if (const auto it = packPathsById.find(id); it != packPathsById.end()) {
          activePaths.push_back(it->second);
        } else if (id.starts_with("file/") && !datapacksDir.empty()) {
          const std::string suffix = id.substr(5);
          const auto candidate =
              datapacksDir /
              std::filesystem::path(std::u8string_view(
                  reinterpret_cast<const char8_t *>(suffix.data()),
                  suffix.size()));
          if (std::filesystem::exists(candidate))
            activePaths.push_back(candidate);
        }
      }
      TransactionalReloadTargets targets;
      targets.worlds = allRuntimeWorlds();
      targets.advancements = &serverAdvancements;
      targets.recipeCatalog = &serverRecipeCatalog;
      targets.previousPacks = blockTagPacks;
      const TransactionalReloadResult reloadRes =
          reloadDataPacksTransactional(targets, activePaths);
      for (const auto &message : reloadRes.diagnostics)
        std::cerr << "TAGS: " << message << std::endl;
      if (!reloadRes.applied) {
        if (outError && !reloadRes.diagnostics.empty())
          *outError = reloadRes.diagnostics.front();
        return false;
      }
      blockTagPacks = std::move(activePaths);
      // Persist committed datapack selection back to runtime worlds and level.dat
      // (aligns with 26.1 MinecraftServer.reloadResources -> worldData.setDataConfiguration).
      std::vector<std::string> committedEnabled;
      committedEnabled.reserve(enabledIds.size());
      for (const std::string &id : enabledIds) {
        if (std::find(committedEnabled.begin(), committedEnabled.end(), id) ==
            committedEnabled.end()) {
          committedEnabled.push_back(id);
        }
      }
      std::vector<std::string> committedDisabled;
      for (const std::string &id : serverDataPacks.disabledPacks) {
        if (std::find(committedEnabled.begin(), committedEnabled.end(), id) ==
                committedEnabled.end() &&
            std::find(committedDisabled.begin(), committedDisabled.end(), id) ==
                committedDisabled.end()) {
          committedDisabled.push_back(id);
        }
      }
      if (serverDataPacks.discoverPacks) {
        for (const std::string &id : serverDataPacks.discoverPacks()) {
          if (std::find(committedEnabled.begin(), committedEnabled.end(), id) ==
                  committedEnabled.end() &&
              std::find(committedDisabled.begin(), committedDisabled.end(), id) ==
                  committedDisabled.end()) {
            committedDisabled.push_back(id);
          }
        }
      }
      serverDataPacks.enabledPacks = committedEnabled;
      serverDataPacks.disabledPacks = committedDisabled;
      serverDataPacks.discoveredPacks.clear();
      for (World *rw : allRuntimeWorlds()) {
        rw->dataPacks().enabledPacks = committedEnabled;
        rw->dataPacks().disabledPacks = committedDisabled;
        rw->dataPacks().discoveredPacks.clear();
      }
      if (worldSet) {
        writeDataPacksToLevelRoot(worldSet->metadata().levelRoot,
                                  committedEnabled, committedDisabled);
        metadataDirty = true;
        if (!readOnlyMode && !ticketedWorldPath.empty()) {
          try {
            saveWorldMetadata(ticketedWorldPath, worldSet->metadata());
          } catch (const std::exception &e) {
            if (serverLogger) {
              serverLogger->warn(
                  "Server thread",
                  std::string("Failed to save level.dat after datapack reload: ") +
                      e.what());
            } else {
              std::cerr << "[Server thread/WARN]: Failed to save level.dat "
                           "after datapack reload: "
                        << e.what() << std::endl;
            }
          }
        }
      }
      for (auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed() &&
            c->session->phase() == Phase::Play) {
          std::vector<Bytes> reloadFrames;
          reloadFrames.push_back(
              encodePlayUpdateTags(data, c->session->world().tagBundle()));
          auto advSync = c->progression.buildInitialSyncFrames(
              data, showAdvancementsRule());
          reloadFrames.insert(reloadFrames.end(),
                              std::make_move_iterator(advSync.begin()),
                              std::make_move_iterator(advSync.end()));
          sendProgressionFrames(*c, std::move(reloadFrames));
        }
      }
      if (world.findFunctionTag("minecraft:load") != nullptr &&
          world.observers().functionExecutor) {
        (void)world.observers().functionExecutor(world, "minecraft:load", true);
      }
      return true;
    };
    serverDataPacks.reloadCallback = reloadDataPacksFn;
    commandContext.dataPacks = &serverDataPacks;
    commandContext.reloadCallback = reloadDataPacksFn;
    commandContext.stopwatches = &serverStopwatches;
    commandContext.setPlayerIdleTimeout = [&](int minutes) {
      playerIdleTimeoutMinutes = std::max(0, minutes);
    };
    world.dataPacks() = serverDataPacks;
    if (worldSet) {
      for (const auto &level : worldSet->levels()) {
        if (level && level->world)
          level->world->dataPacks() = serverDataPacks;
      }
    }
    commandContext.scoreboard = &world.scoreboard();
    commandContext.advancementRegistry = &serverAdvancements;
    commandContext.playerAdvancements =
        [&](const ServerPlayer &player) -> PlayerAdvancements * {
      for (const auto &c : connections) {
        if (isConnectionActive(*c) && !c->session->closed() &&
            c->session->playerEntity().get() == &player)
          return &c->progression.advancements();
      }
      return nullptr;
    };
    const auto installFunctionExecutor = [&](World &targetWorld) {
      targetWorld.observers().functionExecutor =
          [&](World &execWorld, std::string_view id, bool isTag) -> int {
        // Matches 26.1 ServerFunctionManager.getGameLoopSender() ->
        // MinecraftServer.createCommandSourceStack()
        //   .withPermission(LevelBasedPermissionSet.GAMEMASTER)
        //   .withSuppressedOutput()
        // (ServerFunctionManager.java:89-91, MinecraftServer.java:1722-1734).
        command::Source src;
        if (worldSet) {
          src = worldSet->createGameLoopCommandSource(functionPermissionLevel);
          if (!src.world)
            src.world = &execWorld;
        } else {
          src.permissionLevel = functionPermissionLevel;
          src.silent = true;
          src.world = &execWorld;
          const Pos sp = execWorld.worldSpawn;
          src.position = {static_cast<double>(sp.x), static_cast<double>(sp.y),
                          static_cast<double>(sp.z)};
          src.name = "Server";
        }
        World &fnWorld = *src.world;
        if (isTag) {
          std::string_view tagId = id.starts_with('#') ? id.substr(1) : id;
          const auto *entries = fnWorld.findFunctionTag(tagId);
          if (!entries)
            return 0;
          int ran = 0;
          for (const std::string &fnId : *entries) {
            if (fnId.starts_with('#')) {
              ran += fnWorld.observers().functionExecutor(
                  fnWorld, fnId.substr(1), true);
            } else if (const auto *cmds = fnWorld.findFunction(fnId)) {
              for (const std::string &cmd : *cmds)
                ran += std::max(0, commands.run(cmd, src, commandContext));
            }
          }
          return ran;
        }
        const auto *cmds = fnWorld.findFunction(id);
        if (!cmds)
          return 0;
        int ran = 0;
        for (const std::string &cmd : *cmds)
          ran += std::max(0, commands.run(cmd, src, commandContext));
        return ran;
      };
    };
    if (worldSet) {
      for (const auto &level : worldSet->levels())
        if (level && level->world)
          installFunctionExecutor(*level->world);
    } else {
      installFunctionExecutor(world);
    }
    if (!blockTagPacks.empty()) {
      for (const auto &pack : blockTagPacks) {
        (void)serverAdvancements.loadDatapackDirectory(pack);
        (void)serverRecipeCatalog.loadDatapackDirectory(pack);
      }
      const DataPackFunctionLoadResult initFn =
          loadDataPackFunctions(blockTagPacks);
      if (initFn.ok) {
        for (World *rw : allRuntimeWorlds()) {
          rw->functions = initFn.functions;
          rw->functionTags = initFn.functionTags;
        }
      }
      if (world.findFunctionTag("minecraft:load") != nullptr &&
          world.observers().functionExecutor) {
        (void)world.observers().functionExecutor(world, "minecraft:load", true);
      }
    }

    bool autosaveEnabled = true;
    const auto sessionUuidString = [](const auto &s) -> std::string {
      if constexpr (requires { s.uuid(); }) {
        return PlayerListStore::formatUuid(s.uuid());
      } else {
        return PlayerListStore::offlineUuidString(s.username());
      }
    };
    const auto countPlayPlayers = [&](const Connection *exclude = nullptr) -> int {
      int count = 0;
      for (const auto &conn : connections) {
        if (conn && conn.get() != exclude && isConnectionActive(*conn) &&
            !conn->session->closed() &&
            conn->session->phase() == Phase::Play) {
          ++count;
        }
      }
      return count;
    };
    const auto kickSessionImpl = [&](auto &sess, Connection &c,
                                     const std::string &reason) {
      if constexpr (requires { sess.disconnect(reason); }) {
        sess.disconnect(reason);
        if (sess.hasPendingOutput())
          writer.submit(c.transport, sess.takeOutputItems());
        c.transport->closing.store(true, std::memory_order_release);
      } else {
        const Phase ph = sess.phase();
        try {
          OutPacket pkt{};
          if (ph == Phase::Login) {
            std::string escaped;
            escaped.reserve(reason.size());
            for (char ch : reason) {
              if (ch == '"' || ch == '\\')
                escaped.push_back('\\');
              escaped.push_back(ch == '\n' ? ' ' : ch);
            }
            Writer payload;
            payload.string("{\"text\":\"" + escaped + "\"}");
            const int pid = data.packet("login", "clientbound", "login_disconnect");
            pkt.bytes = frame(pid, payload.data);
            pkt.packetId = pid;
          } else if (ph == Phase::Configuration || ph == Phase::Play) {
            const Bytes nbtBytes = encodeNetworkNbt(nbt::Tag::makeString(reason));
            const int pid = data.packet(
                ph == Phase::Configuration ? "configuration" : "play",
                "clientbound", "disconnect");
            pkt.bytes = framePacket(pid, nbtBytes, options.compressionThreshold);
            pkt.packetId = pid;
          }
          if (!pkt.bytes.empty()) {
            writer.submit(c.transport, std::vector<OutPacket>{std::move(pkt)});
          }
        } catch (...) {
        }
        c.transport->closing.store(true, std::memory_order_release);
        detachConnection(c);
      }
    };
    const auto kickConnection = [&](Connection &c, const std::string &reason) {
      if (!c.session || c.detached)
        return;
      kickSessionImpl(*c.session, c, reason);
    };
    const auto setSessionPermImpl = [](auto &sess, int level) {
      if constexpr (requires { sess.setCommandPermissionLevel(level); }) {
        sess.setCommandPermissionLevel(level);
      }
    };
    const auto applyOpLevelToConnection = [&](Connection &c, int level) {
      if (!c.session || c.session->closed())
        return;
      c.effectiveOpLevel = std::clamp(level, 0, 4);
      setSessionPermImpl(*c.session, c.effectiveOpLevel);
      if (c.session->phase() == Phase::Play) {
        c.session->sendEntityEvent(
            c.session->playerId(),
            static_cast<std::uint8_t>(24 + c.effectiveOpLevel),
            EntityEventScope::SelfOnly);
        c.session->sendCommands();
        for (auto &conn : connections) {
          if (conn.get() == &c) {
            flushConnection(conn);
            break;
          }
        }
      }
    };
    const auto checkConnectionLogin = [&](Connection &c) -> bool {
      if (c.loginChecked || !c.session || c.session->closed())
        return !c.detached && c.session && !c.session->closed();
      const Phase ph = c.session->phase();
      if (c.session->username().empty())
        return true;
      if (options.onlineMode && ph == Phase::Login)
        return true; // Wait until Mojang auth settles UUID.
      c.loginChecked = true;
      c.playerUuidStr = sessionUuidString(*c.session);
      const int online = countPlayPlayers(&c);
      if (auto reason = playerListStore.canPlayerLogin(
              c.playerUuidStr, c.session->username(), c.peerIp, online)) {
        kickConnection(c, *reason);
        return false;
      }
      if (!readOnlyMode) {
        playerListStore.cacheUserProfile(c.playerUuidStr,
                                         c.session->username());
      }
      const int opLvl = explicitCommandPermissionLevel
                            ? options.commandPermissionLevel
                            : playerListStore.opLevel(c.playerUuidStr,
                                                      c.session->username());
      applyOpLevelToConnection(c, opLvl);
#ifdef TUFF_CARPET
      carpet::releaseName(commandContext, c.session->username());
#endif
      return true;
    };
    const auto loadConnectionPlayerDataOnJoin = [&](Connection &c) {
      if (c.playerDataLoaded || !c.session || c.session->closed() ||
          c.session->phase() != Phase::Play) {
        return;
      }
      auto player = c.session->playerEntity();
      if (!player)
        return;
      c.playerDataLoaded = true;
      if (c.playerUuidStr.empty())
        c.playerUuidStr = sessionUuidString(*c.session);
      if (!explicitCommandPermissionLevel) {
        c.session->sendEntityEvent(
            c.session->playerId(),
            static_cast<std::uint8_t>(24 + c.effectiveOpLevel),
            EntityEventScope::SelfOnly);
      }
      c.lastActionWall = std::chrono::steady_clock::now();
      c.progression.setAdvancementRegistry(&serverAdvancements);
      c.progression.setRecipeCatalog(&serverRecipeCatalog);
      std::optional<LoadedPlayerData> loaded;
      if (playerDataStorage) {
        try {
          loaded = playerDataStorage->load(c.playerUuidStr, *player);
        } catch (const std::exception &err) {
          std::cerr << "PLAYERDATA_LOAD_ERROR uuid=" << c.playerUuidStr << ": "
                    << err.what() << std::endl;
          loaded.reset();
        }
      }
      if (loaded) {
        c.loadedPlayerDoc = std::move(loaded->rawDocument);
        c.respawnForced = loaded->respawnForced;
        player->respawnForced = loaded->respawnForced;
        if (worldSet && loaded->dimension != c.session->currentDimensionId()) {
          if (DimensionLevel *targetLevel = worldSet->find(loaded->dimension);
              targetLevel && targetLevel->world) {
            const auto pid = static_cast<std::uint64_t>(c.session->playerId());
            for (const auto &lvl : worldSet->levels()) {
              if (lvl && lvl->chunkManager)
                (void)lvl->chunkManager->removePlayer(pid);
            }
            if (targetLevel->chunkManager) {
              auto *targetMgr = targetLevel->chunkManager.get();
              const ChunkTicketPos center{
                  static_cast<int>(std::floor(player->position.x)) >> 4,
                  static_cast<int>(std::floor(player->position.z)) >> 4};
              (void)targetMgr->setPlayer(pid, providesPlayerTicket(loaded->gameMode), center,
                                         loaded->gameMode == 3);
              (void)targetMgr->pump();
              c.session->setManagedResidencyProvider(
                  [targetMgr](int x, int z) {
                    return targetMgr->isManaged({x, z});
                  },
                  [targetMgr]() { return targetMgr->managedChunks(); },
                  /*syncImmediately=*/false);
            } else {
              c.session->setManagedResidencyProvider({}, {},
                                                     /*syncImmediately=*/false);
            }
            c.session->switchDimension(*targetLevel->world, targetLevel->stem,
                                       player->position, player->yaw,
                                       player->pitch, player->deltaMovement);
          }
        } else {
          c.session->teleportPlayer(player->position, player->yaw, player->pitch);
        }
        c.session->setGameMode(loaded->gameMode);
        const auto restoredInv = player->inventory;
        const int restoredSel = player->selectedSlot;
        for (int slot = 0; slot < static_cast<int>(restoredInv.size()); ++slot)
          player->setInventoryItem(slot, restoredInv[static_cast<std::size_t>(slot)]);
        player->setSelectedSlot(restoredSel);
        if (c.loadedPlayerDoc && c.loadedPlayerDoc->value.isCompound()) {
          if (const nbt::Tag *unret =
                  c.loadedPlayerDoc->value.get("tuff_unreturned_menu_items");
              unret && unret->isList()) {
            std::vector<ItemStack> leftovers;
            for (const nbt::Tag &entry : unret->asList()) {
              if (auto st = decodeItemStackNbt(entry); st && !st->empty())
                leftovers.push_back(std::move(*st));
            }
            c.loadedPlayerDoc->value.erase("tuff_unreturned_menu_items");
            if (!leftovers.empty())
              c.session->restoreUnreturnedMenuItems(leftovers);
          }
        }
        c.session->sendSetHealth();
        if (player->onExperienceChanged)
          player->onExperienceChanged();
        if (player->onMobEffectAdded) {
          for (const auto &[_, eff] : player->activeEffects())
            player->onMobEffectAdded(eff);
        }
      }
      nbt::Tag joinProgressionMeta = nbt::Tag::makeCompound();
      if (c.loadedPlayerDoc && c.loadedPlayerDoc->value.isCompound()) {
        joinProgressionMeta = c.loadedPlayerDoc->value;
      }
      joinProgressionMeta.put(
          "Dimension", nbt::Tag::makeString(c.session->currentDimensionId()));
      joinProgressionMeta.put(
          "Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(player->position.x),
                                        nbt::Tag::makeDouble(player->position.y),
                                        nbt::Tag::makeDouble(player->position.z)}));
      c.progression.loadForPlayer(ticketedWorldPath, c.playerUuidStr,
                                  &joinProgressionMeta);
      sendProgressionFrames(
          c, c.progression.buildInitialSyncFrames(data, showAdvancementsRule()));
      // Matches Java 26.1 CustomBossEvent.onPlayerConnect (CustomBossEvent.java:179-183):
      // send Add for every visible custom boss bar that already includes this player.
      {
        std::optional<std::array<std::int32_t, 4>> playerUuidWords;
        if (player->uuid[0] != 0 || player->uuid[1] != 0 ||
            player->uuid[2] != 0 || player->uuid[3] != 0) {
          playerUuidWords = player->uuid;
        } else {
          const Uuid &u = c.session->uuid();
          bool nonZero = false;
          for (std::uint8_t b : u) {
            if (b != 0) {
              nonZero = true;
              break;
            }
          }
          if (nonZero) {
            std::array<std::int32_t, 4> words{};
            for (std::size_t i = 0; i < 4; ++i) {
              const std::uint32_t w =
                  (static_cast<std::uint32_t>(u[i * 4 + 0]) << 24) |
                  (static_cast<std::uint32_t>(u[i * 4 + 1]) << 16) |
                  (static_cast<std::uint32_t>(u[i * 4 + 2]) << 8) |
                  static_cast<std::uint32_t>(u[i * 4 + 3]);
              words[i] = static_cast<std::int32_t>(w);
            }
            playerUuidWords = words;
          }
        }
        if (playerUuidWords) {
          for (const CustomBossBar *bar :
               BossBarManager::forWorld(c.session->world()).list()) {
            if (bar && bar->visible && bar->hasPlayerUuid(*playerUuidWords)) {
              if (c.visibleCustomBossBars.insert(bar->uuidWords).second) {
                c.session->sendBossEventRaw(encodeBossEventAdd(*bar, data));
              }
            }
          }
        }
      }
    };
    const auto saveAllWorldAndPlayerData = [&](bool flush, bool force = false) {
      // Matches 26.1 MinecraftServer.saveEverything (MinecraftServer.java:654-667):
      // always save connected players, world metadata/clocks/tickets, and POIs
      // even when /save-off is active; terrain chunk writes are forced when
      // force=true (/save-all [flush]) and gated per-dimension by
      // autoSaveEnabled() on periodic autosave (force=false).
      retryPendingDisconnectSaves();
      bool playersSaved = pendingDisconnectSaves.empty();
      for (auto &c : connections) {
        if (c && isConnectionActive(*c) && !saveConnectionPlayerData(*c))
          playersSaved = false;
      }
#ifdef TUFF_CARPET
      if (!fakeInventories.saveAll(commandContext))
        playersSaved = false;
#endif
      std::string worldError;
      if (worldSet && !readOnlyMode) {
        try {
          (void)worldSet->saveAllChunks(flush, force, &worldError);
          if (gameRulesDirty && !ticketedWorldPath.empty()) {
            saveWorldGameRules(ticketedWorldPath, worldSet->metadata().gameRules);
            gameRulesDirty = false;
          }
        } catch (const std::exception &err) {
          worldError += std::string(" world save exception: ") + err.what();
        }
      }
      if (!worldError.empty())
        std::cerr << "WORLD_SAVE_ERROR " << worldError << std::endl;
      return playersSaved && worldError.empty();
    };
    const auto enforceWhitelistOnline = [&]() {
      // Aligns with 26.1 MinecraftServer.kickUnlistedPlayers (MinecraftServer.java:1701-1712):
      // check actual whitelist membership WITHOUT exempting operators during online enforcement.
      if (!playerListStore.whitelistEnabled() ||
          !playerListStore.enforceWhitelist()) {
        return;
      }
      for (auto &c : connections) {
        if (!c || !isConnectionActive(*c) || c->session->closed())
          continue;
        if (c->session->phase() != Phase::Play)
          continue;
        const std::string uuid = c->playerUuidStr.empty()
                                     ? sessionUuidString(*c->session)
                                     : c->playerUuidStr;
        if (!playerListStore.isWhitelisted(uuid, c->session->username())) {
          kickConnection(*c, "You are not white-listed on this server!");
        }
      }
    };
    const auto equalsIgnoreCaseAscii = [](std::string_view a,
                                          std::string_view b) -> bool {
      if (a.size() != b.size())
        return false;
      for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
          return false;
        }
      }
      return true;
    };
    const auto findOnlineByName = [&](std::string_view name)
        -> std::vector<std::shared_ptr<Connection>> {
      std::vector<std::shared_ptr<Connection>> matched;
      for (auto &c : connections) {
        if (c && isConnectionActive(*c) && !c->session->closed() &&
            !c->session->username().empty() &&
            equalsIgnoreCaseAscii(c->session->username(), name)) {
          matched.push_back(c);
        }
      }
      return matched;
    };
    const auto isZeroUuid = [](const Uuid &u) noexcept -> bool {
      for (std::uint8_t b : u)
        if (b != 0)
          return false;
      return true;
    };
    const auto isZeroUuidString = [](std::string_view s) noexcept -> bool {
      return s.empty() || s == "00000000-0000-0000-0000-000000000000";
    };
    const auto isSessionOperator = [&](const Session &s) -> bool {
      const std::string uuid =
          isZeroUuid(s.uuid()) ? std::string{} : sessionUuidString(s);
      return playerListStore.isOp(uuid, s.username());
    };
    const auto isConnectionOperator = [&](const Connection &c) -> bool {
      if (!c.session || c.session->closed())
        return false;
      const std::string uuid = !isZeroUuidString(c.playerUuidStr)
                                   ? c.playerUuidStr
                                   : (isZeroUuid(c.session->uuid())
                                          ? std::string{}
                                          : sessionUuidString(*c.session));
      return playerListStore.isOp(uuid, c.session->username());
    };
    const auto findOnlineByProfile =
        [&](const ResolvedProfile &profile)
            -> std::vector<std::shared_ptr<Connection>> {
      std::vector<std::shared_ptr<Connection>> matched;
      for (auto &c : connections) {
        if (!c || !isConnectionActive(*c) || c->session->closed())
          continue;
        const std::string connUuid =
            !isZeroUuidString(c->playerUuidStr)
                ? c->playerUuidStr
                : (isZeroUuid(c->session->uuid())
                       ? std::string{}
                       : sessionUuidString(*c->session));
        if ((!profile.uuid.empty() && !isZeroUuidString(connUuid) &&
             connUuid == profile.uuid) ||
            (!profile.name.empty() && !c->session->username().empty() &&
             equalsIgnoreCaseAscii(c->session->username(), profile.name))) {
          matched.push_back(c);
        }
      }
      return matched;
    };
    const auto collectOnlineProfiles = [&]() -> std::vector<ResolvedProfile> {
      std::vector<ResolvedProfile> profiles;
      profiles.reserve(connections.size());
      for (const auto &c : connections) {
        if (!c || !isConnectionActive(*c) || c->session->closed() ||
            c->session->username().empty()) {
          continue;
        }
        const std::string uuid =
            !isZeroUuidString(c->playerUuidStr)
                ? c->playerUuidStr
                : (isZeroUuid(c->session->uuid())
                       ? std::string{}
                       : sessionUuidString(*c->session));
        // Skip sessions whose UUID is still all zeros (not yet finished login)
        // so they never shadow valid cached profiles in usercache.json.
        if (isZeroUuidString(uuid))
          continue;
        profiles.push_back(ResolvedProfile{uuid, c->session->username()});
      }
      return profiles;
    };
    // Aligns with GameProfileArgument.java:46-66,98-118:
    // supports player selectors (@p/@a/@r/@s) and player names; in online mode
    // never fabricates an Offline UUID for unknown accounts.
    const auto resolveGameProfileTargets =
        [&](const command::Context &ctx, command::Source &src,
            const command::EntitySelector &sel,
            std::vector<ResolvedProfile> &out) -> bool {
      out.clear();
      if (sel.usesSelector) {
        const auto matched = sel.findPlayers(ctx, src);
        if (matched.empty()) {
          src.failure("argument.entity.notfound.player");
          return false;
        }
        for (ServerPlayer *sp : matched) {
          if (!sp)
            continue;
          std::string uuid;
          for (const auto &c : connections) {
            if (c && isConnectionActive(*c) && !c->session->closed() &&
                c->session->playerEntity().get() == sp) {
              uuid = !isZeroUuidString(c->playerUuidStr)
                         ? c->playerUuidStr
                         : (isZeroUuid(c->session->uuid())
                                ? std::string{}
                                : sessionUuidString(*c->session));
              break;
            }
          }
          if (isZeroUuidString(uuid))
            uuid = PlayerListStore::formatUuid(uuidFromWords(sp->uuid));
          if (isZeroUuidString(uuid))
            continue;
          out.push_back(ResolvedProfile{std::move(uuid), sp->username});
        }
        return !out.empty();
      }
      const std::string name = sel.playerName.value_or("");
      const auto onlineProfiles = collectOnlineProfiles();
      auto resolved = playerListStore.resolveProfile(name, options.onlineMode,
                                                     onlineProfiles);
      if (!resolved) {
        src.failure("argument.player.unknown");
        return false;
      }
      out.push_back(std::move(*resolved));
      return true;
    };
    commandContext.modifyRecipes = [&](ServerPlayer &player,
                                       std::string_view recipeIdOrWildcard,
                                       bool give) -> int {
      for (auto &c : connections) {
        if (!c || !isConnectionActive(*c) || c->session->closed())
          continue;
        auto pe = c->session->playerEntity();
        if (pe.get() != &player)
          continue;
        std::vector<Bytes> frames;
        const std::vector<std::string> ids{std::string(recipeIdOrWildcard)};
        const int changed =
            give ? c->progression.grantRecipes(ids, data, frames)
                 : c->progression.revokeRecipes(ids, data, frames);
        auto dirtyAdv = c->progression.flushDirtyFrames(data, showAdvancementsRule());
        frames.insert(frames.end(), std::make_move_iterator(dirtyAdv.begin()),
                      std::make_move_iterator(dirtyAdv.end()));
        sendProgressionFrames(*c, std::move(frames));
        return changed;
      }
      return 0;
    };
    commandContext.stopSound = [&](const std::vector<int> &targetPlayerIds,
                                   std::optional<std::string_view> soundId,
                                   std::optional<std::uint8_t> source) -> int {
      int sent = 0;
      for (auto &c : connections) {
        if (!c || !isConnectionActive(*c) || c->session->closed())
          continue;
        auto pe = c->session->playerEntity();
        if (!pe)
          continue;
        if (std::find(targetPlayerIds.begin(), targetPlayerIds.end(), pe->id) !=
            targetPlayerIds.end()) {
          c->session->sendStopSound(soundId, source);
          flushConnection(c);
          ++sent;
        }
      }
      return sent;
    };
    commandContext.setPlayerCamera = [&](ServerPlayer &player, Entity *target) {
      for (auto &c : connections) {
        if (!c || !isConnectionActive(*c) || c->session->closed())
          continue;
        auto pe = c->session->playerEntity();
        if (pe.get() != &player)
          continue;
        c->session->sendSetCamera(target ? target->id : player.id);
        flushConnection(c);
        return;
      }
    };

    // Dedicated Server Admin Commands:
    // /op, /deop, /whitelist, /ban, /ban-ip, /banlist, /pardon, /pardon-ip,
    // /kick, /save-all, /save-off, /save-on, /stop
    {
      using command::argument;
      using command::CommandContext;
      using command::Context;
      using command::literal;
      using command::Source;
      using CmdNode = command::Node;
      commands.registerCommand(
          literal("op")
              .requiresPermission(3)
              .then(argument("targets", CmdNode::ArgumentKind::Players)
                        .executes([&](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                          std::vector<ResolvedProfile> targets;
                          if (!resolveGameProfileTargets(
                                  ctx, src, cc.getSelector("targets"), targets))
                            return 0;
                          int count = 0;
                          for (const auto &target : targets) {
                            if (!playerListStore.addOp(target.uuid,
                                                       target.name)) {
                              continue;
                            }
                            ++count;
                            const int lvl = playerListStore.opLevel(
                                target.uuid, target.name);
                            for (auto &c : findOnlineByProfile(target))
                              applyOpLevelToConnection(*c, lvl);
                            src.success("commands.op.success", {target.name},
                                        true);
                          }
                          if (count == 0) {
                            src.failure("commands.op.failed");
                            return 0;
                          }
                          return count;
                        })));
      commands.registerCommand(
          literal("deop")
              .requiresPermission(3)
              .then(argument("targets", CmdNode::ArgumentKind::Players)
                        .executes([&](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                          std::vector<ResolvedProfile> targets;
                          if (!resolveGameProfileTargets(
                                  ctx, src, cc.getSelector("targets"), targets))
                            return 0;
                          int count = 0;
                          for (const auto &target : targets) {
                            const bool removed =
                                playerListStore.removeOp(target.uuid) ||
                                playerListStore.removeOp(target.name);
                            if (!removed)
                              continue;
                            ++count;
                            for (auto &c : findOnlineByProfile(target))
                              applyOpLevelToConnection(*c, 0);
                            src.success("commands.deop.success", {target.name},
                                        true);
                          }
                          if (count == 0) {
                            src.failure("commands.deop.failed");
                            return 0;
                          }
                          enforceWhitelistOnline();
                          return count;
                        })));
      commands.registerCommand(
          literal("whitelist")
              .requiresPermission(3)
              .then(literal("on").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    if (playerListStore.whitelistEnabled()) {
                      src.failure("commands.whitelist.alreadyOn");
                      return 0;
                    }
                    if (readOnlyMode) {
                      playerListStore.setWhitelistEnabled(true);
                    } else {
                      (void)playerListStore.setWhitelistEnabledPersistent(true);
                    }
                    if (loadedProps)
                      loadedProps->whiteList = true;
                    if (effectiveConfig)
                      effectiveConfig->whiteList.value = true;
                    enforceWhitelistOnline();
                    src.success("commands.whitelist.enabled", {}, true);
                    return 1;
                  }))
              .then(literal("off").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    if (!playerListStore.whitelistEnabled()) {
                      src.failure("commands.whitelist.alreadyOff");
                      return 0;
                    }
                    if (readOnlyMode) {
                      playerListStore.setWhitelistEnabled(false);
                    } else {
                      (void)playerListStore.setWhitelistEnabledPersistent(
                          false);
                    }
                    if (loadedProps)
                      loadedProps->whiteList = false;
                    if (effectiveConfig)
                      effectiveConfig->whiteList.value = false;
                    src.success("commands.whitelist.disabled", {}, true);
                    return 1;
                  }))
              .then(literal("list").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    const auto &wl = playerListStore.whitelist();
                    if (wl.empty()) {
                      src.success("commands.whitelist.none");
                      return 0;
                    }
                    std::string joined;
                    for (std::size_t i = 0; i < wl.size(); ++i) {
                      if (i > 0)
                        joined += ", ";
                      joined += wl[i].name;
                    }
                    src.success("commands.whitelist.list",
                                {std::to_string(wl.size()),
                                 std::to_string(wl.size()), joined});
                    return static_cast<int>(wl.size());
                  }))
              .then(literal("reload").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    playerListStore.loadWhitelist(false);
                    enforceWhitelistOnline();
                    src.success("commands.whitelist.reloaded", {}, true);
                    return 1;
                  }))
              .then(literal("add").then(
                  argument("targets", CmdNode::ArgumentKind::Players)
                      .executes([&](const Context &ctx, Source &src,
                                    const CommandContext &cc) -> int {
                        std::vector<ResolvedProfile> targets;
                        if (!resolveGameProfileTargets(
                                ctx, src, cc.getSelector("targets"), targets))
                          return 0;
                        int count = 0;
                        for (const auto &target : targets) {
                          if (!playerListStore.addWhitelist(target.uuid,
                                                            target.name)) {
                            continue;
                          }
                          ++count;
                          src.success("commands.whitelist.add.success",
                                      {target.name}, true);
                        }
                        if (count == 0) {
                          src.failure("commands.whitelist.add.failed");
                          return 0;
                        }
                        return count;
                      })))
              .then(literal("remove").then(
                  argument("targets", CmdNode::ArgumentKind::Players)
                      .executes([&](const Context &ctx, Source &src,
                                    const CommandContext &cc) -> int {
                        std::vector<ResolvedProfile> targets;
                        if (!resolveGameProfileTargets(
                                ctx, src, cc.getSelector("targets"), targets))
                          return 0;
                        int count = 0;
                        for (const auto &target : targets) {
                          const bool removed =
                              playerListStore.removeWhitelist(target.uuid) ||
                              playerListStore.removeWhitelist(target.name);
                          if (!removed)
                            continue;
                          ++count;
                          src.success("commands.whitelist.remove.success",
                                      {target.name}, true);
                        }
                        if (count == 0) {
                          src.failure("commands.whitelist.remove.failed");
                          return 0;
                        }
                        enforceWhitelistOnline();
                        return count;
                      }))));
      auto executeBan = [&](const Context &ctx, Source &src,
                            const command::EntitySelector &sel,
                            std::optional<std::string> reason) -> int {
        std::vector<ResolvedProfile> targets;
        if (!resolveGameProfileTargets(ctx, src, sel, targets))
          return 0;
        const std::string senderName =
            src.name.empty() ? std::string("Server") : src.name;
        const std::string reasonStr =
            reason.value_or("Banned by an operator.");
        int count = 0;
        for (const auto &target : targets) {
          if (playerListStore.isPlayerBanned(target.uuid, target.name))
            continue;
          if (!playerListStore.banPlayer(target.uuid, target.name, reason,
                                         senderName)) {
            continue;
          }
          ++count;
          for (auto &c : findOnlineByProfile(target))
            kickConnection(*c, "You are banned from this server.\nReason: " +
                                   reasonStr);
          src.success("commands.ban.success", {target.name, reasonStr}, true);
        }
        if (count == 0) {
          src.failure("commands.ban.failed");
          return 0;
        }
        return count;
      };
      commands.registerCommand(
          literal("ban")
              .requiresPermission(3)
              .then(argument("targets", CmdNode::ArgumentKind::Players)
                        .executes([executeBan](const Context &ctx, Source &src,
                                               const CommandContext &cc) {
                          return executeBan(ctx, src, cc.getSelector("targets"),
                                            std::nullopt);
                        })
                        .then(argument("reason",
                                       CmdNode::ArgumentKind::StringGreedy)
                                  .executes([executeBan](
                                                const Context &ctx, Source &src,
                                                const CommandContext &cc) {
                                    return executeBan(
                                        ctx, src, cc.getSelector("targets"),
                                        cc.getString("reason"));
                                  }))));
      auto executeBanIp = [&](Source &src, const std::string &target,
                              std::optional<std::string> reason) -> int {
        std::string ip = PlayerListStore::normalizeIpAddress(target);
        const bool looksLikeIp =
            (ip.find('.') != std::string::npos ||
             ip.find(':') != std::string::npos);
        if (!looksLikeIp) {
          auto matches = findOnlineByName(target);
          if (matches.empty() || matches.front()->peerIp.empty()) {
            src.failure("commands.banip.invalid");
            return 0;
          }
          ip = matches.front()->peerIp;
        }
        const std::string senderName =
            src.name.empty() ? std::string("Server") : src.name;
        if (!playerListStore.banIp(ip, reason, senderName)) {
          src.failure("commands.banip.failed");
          return 0;
        }
        const std::string reasonStr =
            reason.value_or("Banned by an operator.");
        for (auto &c : connections) {
          if (c && isConnectionActive(*c) && !c->session->closed() &&
              c->peerIp == ip) {
            kickConnection(*c,
                           "Your IP address is banned from this server.\nReason: " +
                               reasonStr);
          }
        }
        src.success("commands.banip.success", {ip, reasonStr}, true);
        return 1;
      };
      commands.registerCommand(
          literal("ban-ip")
              .requiresPermission(3)
              .then(argument("target", CmdNode::ArgumentKind::StringWord)
                        .executes([executeBanIp](const Context &, Source &src,
                                                 const CommandContext &cc) {
                          return executeBanIp(src, cc.getString("target"),
                                              std::nullopt);
                        })
                        .then(argument("reason",
                                       CmdNode::ArgumentKind::StringGreedy)
                                  .executes([executeBanIp](
                                                const Context &, Source &src,
                                                const CommandContext &cc) {
                                    return executeBanIp(src,
                                                        cc.getString("target"),
                                                        cc.getString("reason"));
                                  }))));
      auto listBans = [&](Source &src, bool showPlayers, bool showIps) -> int {
        int total = 0;
        if (showPlayers)
          total += static_cast<int>(playerListStore.bannedPlayers().size());
        if (showIps)
          total += static_cast<int>(playerListStore.bannedIps().size());
        if (total == 0) {
          src.success("commands.banlist.none");
          return 0;
        }
        src.success("commands.banlist.list", {std::to_string(total)});
        return total;
      };
      commands.registerCommand(
          literal("banlist")
              .requiresPermission(3)
              .executes([listBans](const Context &, Source &src,
                                   const CommandContext &) {
                return listBans(src, true, true);
              })
              .then(literal("ips").executes(
                  [listBans](const Context &, Source &src,
                             const CommandContext &) {
                    return listBans(src, false, true);
                  }))
              .then(literal("players").executes(
                  [listBans](const Context &, Source &src,
                             const CommandContext &) {
                    return listBans(src, true, false);
                  })));
      commands.registerCommand(
          literal("pardon")
              .requiresPermission(3)
              .then(argument("targets", CmdNode::ArgumentKind::Players)
                        .executes([&](const Context &ctx, Source &src,
                                      const CommandContext &cc) -> int {
                          std::vector<ResolvedProfile> targets;
                          if (!resolveGameProfileTargets(
                                  ctx, src, cc.getSelector("targets"), targets))
                            return 0;
                          int count = 0;
                          for (const auto &target : targets) {
                            const bool removed =
                                playerListStore.pardonPlayer(target.uuid) ||
                                playerListStore.pardonPlayer(target.name);
                            if (!removed)
                              continue;
                            ++count;
                            src.success("commands.pardon.success",
                                        {target.name}, true);
                          }
                          if (count == 0) {
                            src.failure("commands.pardon.failed");
                            return 0;
                          }
                          return count;
                        })));
      commands.registerCommand(
          literal("pardon-ip")
              .requiresPermission(3)
              .then(argument("target", CmdNode::ArgumentKind::StringWord)
                        .executes([&](const Context &, Source &src,
                                      const CommandContext &cc) -> int {
                          const std::string ip =
                              PlayerListStore::normalizeIpAddress(
                                  cc.getString("target"));
                          if (ip.empty()) {
                            src.failure("commands.pardonip.invalid");
                            return 0;
                          }
                          if (!playerListStore.pardonIp(ip)) {
                            src.failure("commands.pardonip.failed");
                            return 0;
                          }
                          src.success("commands.pardonip.success", {ip}, true);
                          return 1;
                        })));
      auto executeKick = [&](Source &src, const std::string &target,
                             std::string reason) -> int {
        auto matches = findOnlineByName(target);
        if (matches.empty()) {
          src.failure("commands.kick.player.notFound");
          return 0;
        }
        for (auto &c : matches) {
          kickConnection(*c, reason);
          src.success("commands.kick.success", {target, reason}, true);
        }
        return static_cast<int>(matches.size());
      };
      commands.registerCommand(
          literal("kick")
              .requiresPermission(3)
              .then(argument("targets", CmdNode::ArgumentKind::StringWord)
                        .executes([executeKick](const Context &, Source &src,
                                                const CommandContext &cc) {
                          return executeKick(src, cc.getString("targets"),
                                             "Kicked by an operator.");
                        })
                        .then(argument("reason",
                                       CmdNode::ArgumentKind::StringGreedy)
                                  .executes([executeKick](
                                                const Context &, Source &src,
                                                const CommandContext &cc) {
                                    return executeKick(src,
                                                       cc.getString("targets"),
                                                       cc.getString("reason"));
                                  }))));
      commands.registerCommand(
          literal("save-all")
              .requiresPermission(4)
              .executes([&](const Context &, Source &src,
                            const CommandContext &) -> int {
                src.success("commands.save.saving");
                if (!saveAllWorldAndPlayerData(false, true)) {
                  src.failure("Could not save all world or player data. "
                              "Check the server log.");
                  return 0;
                }
                src.success("commands.save.success", {}, true);
                return 1;
              })
              .then(literal("flush").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    src.success("commands.save.saving");
                    if (!saveAllWorldAndPlayerData(true, true)) {
                      src.failure("Could not save all world or player data. "
                                  "Check the server log.");
                      return 0;
                    }
                    src.success("commands.save.success", {}, true);
                    return 1;
                  })));
      commands.registerCommand(
          literal("save-off")
              .requiresPermission(4)
              .executes([&](const Context &, Source &src,
                            const CommandContext &) -> int {
                if (!autosaveEnabled) {
                  src.failure("commands.save.alreadyOff");
                  return 0;
                }
                autosaveEnabled = false;
                if (worldSet)
                  (void)worldSet->setAutoSaveEnabled(false);
                src.success("commands.save.disabled", {}, true);
                return 1;
              }));
      commands.registerCommand(
          literal("save-on")
              .requiresPermission(4)
              .executes([&](const Context &, Source &src,
                            const CommandContext &) -> int {
                if (autosaveEnabled) {
                  src.failure("commands.save.alreadyOn");
                  return 0;
                }
                autosaveEnabled = true;
                if (worldSet)
                  (void)worldSet->setAutoSaveEnabled(true);
                src.success("commands.save.enabled", {}, true);
                return 1;
              }));
      commands.registerCommand(
          literal("stop")
              .requiresPermission(4)
              .executes([&](const Context &, Source &src,
                            const CommandContext &) -> int {
                src.success("commands.stop.stopping", {}, true);
                stopRequested = 1;
                tuff::server::requestStop();
                return 1;
              }));
      commands.registerCommand(
          literal("tuff")
              .requiresPermission(4)
              .then(literal("status").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    std::ostringstream oss;
                    oss << "TuffMC status: players=" << countPlayPlayers()
                        << "/" << maxPlayers
                        << " loaded_chunks=" << world.chunkMap().worldChunkCount()
                        << " entities=" << world.entities.size()
                        << " read_only=" << (readOnlyMode ? "true" : "false");
                    if (compatReport) {
                      oss << " compat="
                          << tuff::storage::compatTierName(compatReport->tier);
                    }
                    src.success(oss.str());
                    return 1;
                  }))
              .then(literal("config")
                        .executes([&](const Context &, Source &src,
                                      const CommandContext &) {
                          if (effectiveConfig)
                            src.success(effectiveConfig->formatConfigReport());
                          else
                            src.success("Running in Dev CLI dialect");
                          return 1;
                        })
                        .then(argument("key", CmdNode::ArgumentKind::StringWord)
                                  .executes([&](const Context &, Source &src,
                                                const CommandContext &cc) {
                                    if (effectiveConfig)
                                      src.success(
                                          effectiveConfig->formatConfigReport(
                                              cc.getString("key")));
                                    else
                                      src.success("Running in Dev CLI dialect");
                                    return 1;
                                  })))
              .then(literal("compat").executes(
                  [&](const Context &, Source &src, const CommandContext &) {
                    if (compatReport)
                      src.success(compatReport->formatText());
                    else
                      src.success("World compat preflight not active (Dev mode)");
                    return 1;
                  })));
    }
    std::array<std::int64_t, 100> tickTimes{};
    std::int64_t aggregatedTickNanos = 0;
    std::int64_t tickCount = 0;
    std::uint64_t tickStateRevision = tickRate.stateRevision();
    std::uint64_t tickStepRevision = tickRate.stepRevision();
    tuff::net::TickPacingClock tickClock(std::chrono::steady_clock::now());
    // Matches 26.1 MinecraftServer.computeNextAutosaveInterval (MinecraftServer.java:1064-1075):
    // compute in float and truncate via static_cast<int> before clamping to >= 100 ticks.
    auto computeNextAutosaveInterval = [&]() -> int {
      float ticksPerSecond = tickRate.tickrate();
      if (tickRate.isSprinting()) {
        const std::int64_t estimatedTickTimeNanos =
            std::max<std::int64_t>(0, commandContext.averageTickTimeNanos) + 1;
        ticksPerSecond = 1.0e9f / static_cast<float>(estimatedTickTimeNanos);
      }
      if (!std::isfinite(ticksPerSecond) || ticksPerSecond <= 0.0f)
        ticksPerSecond = 20.0f;
      const float targetTicks = ticksPerSecond * 300.0f;
      if (targetTicks >= static_cast<float>(std::numeric_limits<int>::max()))
        return std::numeric_limits<int>::max();
      return std::max(100, static_cast<int>(targetTicks));
    };
    int ticksUntilAutosave = computeNextAutosaveInterval();
    std::int64_t emptyTicks = 0;
    int ticks = 0;
    TickTimingWindow timingWindow;
    double totalTickMilliseconds = 0, maxTickMilliseconds = 0;
    // Console front end: the same dispatcher the client uses, with a source at
    // owner level so the local operator can drive /tick without an op list.
    if (dedicatedMode) {
      tuff::server::installSignalHandlers();
      if (serverLogger) {
        const double elapsedSec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                          serverStartTime)
                .count();
        std::ostringstream doneMsg;
        doneMsg << "Done (" << std::fixed << std::setprecision(3) << elapsedSec
                << "s)! For help, type \"help\"";
        serverLogger->info("Server thread", doneMsg.str());
      }
    }
    ConsoleInput console(consoleEnabled);
    ServerWatchdog watchdog(watchdogMaxTickTimeMs, serverDir,
                            serverLogger.get());
    watchdog.start(tickClock.nextTick());
    if (consoleEnabled && !dedicatedMode)
      std::cout << "CONSOLE ready: type /tick ... (stop to shut down)"
                << std::endl;
    while (!stopRequested && !tuff::server::isStopRequested() &&
           (!maxTicks || ticks < maxTicks)) {
#ifdef TUFF_CARPET
      applyCarpetDistances();
#endif
      if (worldSet) {
        worldSet->pumpAll();
        for (auto &c : connections)
          if (isConnectionActive(*c))
            flushConnection(c);
      }
      // Console commands run on the server thread between ticks, so they can
      // never interleave with a running simulation.
      if (consoleEnabled)
        for (std::string line; console.next(line);) {
          while (!line.empty() && line.front() == '/')
            line.erase(line.begin());
          if (line == "stop" || line == "quit" || line == "exit") {
            stopRequested = 1;
            break;
          }
          if (line == "reload") {
            const auto prevEnabled = serverDataPacks.enabledPacks;
            const auto prevDisabled = serverDataPacks.disabledPacks;
            auto candidateEnabled = serverDataPacks.enabledPacks;
            if (serverDataPacks.discoverPacks) {
              for (const std::string &pack : serverDataPacks.discoverPacks()) {
                if (!serverDataPacks.isDisabled(pack) &&
                    std::find(candidateEnabled.begin(), candidateEnabled.end(),
                              pack) == candidateEnabled.end()) {
                  candidateEnabled.push_back(pack);
                }
              }
            }
            serverDataPacks.enabledPacks = candidateEnabled;
            if (!reloadDataPacksFn(candidateEnabled, nullptr)) {
              serverDataPacks.enabledPacks = prevEnabled;
              serverDataPacks.disabledPacks = prevDisabled;
              std::cout << "BLOCK_TAGS reload failed; previous snapshot retained" << std::endl;
            } else {
              std::cout << "BLOCK_TAGS reload complete" << std::endl;
            }
            continue;
          }
          if (line.empty())
            continue;
          if (line == "?")
            line = "help";
          command::Source source;
          if (worldSet) {
            source = worldSet->createCommandSourceStack();
            if (!source.world)
              source.world = &world;
          } else {
            source.permissionLevel = 4;
            source.name = "Server";
            source.world = &world;
            source.position = options.spawn;
          }
          const int rc = commands.run(line, source, commandContext);
          if (rc < 0 && source.messages.empty() && !source.hadFailure) {
            std::cout << "Unknown or incomplete command: " << line << std::endl;
            continue;
          }
          for (const auto &message : source.messages) {
            std::cout << (message.failure ? "[FAIL] " : "")
                      << formatConsole(message) << std::endl;
            // Aligns with 26.1 DedicatedServer.shouldInformAdmins + CommandSourceStack.broadcastToAdmins:
            // gate console-to-OP broadcast on broadcast-console-to-ops + send_command_feedback + isOp
            // (keeping log_admin_commands strictly for server log output).
            const bool sendFeedbackRule =
                worldSet ? worldSet->metadata().gameRules.sendCommandFeedback
                         : world.rules.sendCommandFeedback;
            if (message.broadcast && broadcastConsoleToOps && sendFeedbackRule)
              for (auto &c : connections)
                if (isConnectionActive(*c) && !c->session->closed() &&
                    c->session->phase() == Phase::Play &&
                    isConnectionOperator(*c)) {
                  c->session->sendCommandMessage(message);
                  flushConnection(c);
                }
          }
        }
      if (stopRequested)
        break;
      // Client socket readiness and decoding belong to NetworkReader. Only
      // acceptance stays here so constructing a Session is world-thread-only.
      pollfd listenerFd{listener.get(), POLLIN, 0};
      const int timeoutMs = tickClock.pollTimeoutMs(
          std::chrono::steady_clock::now(), tickRate.isSprinting());
      watchdog.beginSocketWait();
      networkReader.wait(timeoutMs);
#ifdef _WIN32
      int pollResult = WSAPoll(&listenerFd, 1, 0);
#else
      int pollResult = ::poll(&listenerFd, 1, 0);
#endif
      watchdog.endSocketWait(tickClock.nextTick(), ticks,
                             static_cast<int>(connections.size()),
                             static_cast<double>(tickRate.nanosecondsPerTick()) /
                                 1.0e6);
      if (pollResult < 0) {
        if (stopRequested)
          break;
#ifndef _WIN32
        if (errno == EINTR)
          pollResult = 0;
        else
          throw ProtocolError("poll failed");
#else
        throw ProtocolError("WSAPoll failed");
#endif
      }
      if (pollResult > 0 && (listenerFd.revents & POLLIN) != 0) {
        Socket socket(accept(listener.get(), nullptr, nullptr));
        const std::size_t acceptLimit =
            static_cast<std::size_t>(std::max(maxPlayers + 8, 64));
        if (socket.get() != invalidSocket && connections.size() < acceptLimit) {
          nonblocking(socket.get());
          setTcpNoDelay(socket.get());
          auto sessionOptions = options;
          auto configureExtendedOptions = [&](auto &opts) {
            if constexpr (requires { opts.maxPlayers; })
              opts.maxPlayers = maxPlayers;
            if constexpr (requires { opts.motd; })
#ifdef TUFF_CARPET
              opts.motd = (carpet::customMOTD == "_" || readOnlyMode)
                              ? motd : carpet::customMOTD;
#else
              opts.motd = motd;
#endif
            if constexpr (requires { opts.simulationDistance; })
              opts.simulationDistance = simulationDistance;
            if constexpr (requires { opts.allowFlight; })
              opts.allowFlight = allowFlight;
            if constexpr (requires { opts.hardcore; })
              opts.hardcore = worldHardcore;
            if constexpr (requires { opts.acceptsTransfers; })
              opts.acceptsTransfers = acceptsTransfers;
            if constexpr (requires { opts.spawnProtectionRadius; })
              opts.spawnProtectionRadius = spawnProtection;
            if constexpr (requires { opts.hasOperators; }) {
              opts.hasOperators = [&]() -> bool {
                return !playerListStore.ops().empty();
              };
            }
            if constexpr (requires { opts.isOperatorSession; }) {
              opts.isOperatorSession = [&](const Session &s) -> bool {
                return isSessionOperator(s);
              };
            }
            if constexpr (requires { opts.onCommandBroadcast; }) {
              opts.onCommandBroadcast = [&](std::string_view senderName,
                                            const command::Message &message) {
                const bool sendFeedbackRule =
                    worldSet
                        ? worldSet->metadata().gameRules.sendCommandFeedback
                        : world.rules.sendCommandFeedback;
                const bool logAdminsRule =
                    worldSet ? worldSet->metadata().gameRules.logAdminCommands
                             : world.rules.logAdminCommands;
                if (sendFeedbackRule) {
                  for (auto &conn : connections) {
                    if (!conn || !isConnectionActive(*conn) ||
                        conn->session->closed() ||
                        conn->session->phase() != Phase::Play) {
                      continue;
                    }
                    if (conn->session->username() == senderName)
                      continue;
                    if (isConnectionOperator(*conn)) {
                      conn->session->sendCommandMessage(message);
                      flushConnection(conn);
                    }
                  }
                }
                if (logAdminsRule) {
                  const std::string line = "[" + std::string(senderName) + ": " +
                                           formatConsole(message) + "]";
                  if (serverLogger)
                    serverLogger->info("Server thread", line);
                  else
                    std::cout << line << std::endl;
                }
              };
            }
            if constexpr (requires { opts.onlineCount; }) {
              opts.onlineCount = [&]() -> int {
#ifdef TUFF_CARPET
                if (carpet::allowListingFakePlayers)
                  return countPlayPlayers() + carpet::fakeCount(commandContext);
#endif
                return countPlayPlayers();
              };
            }
            if constexpr (requires { opts.peerSessions; }) {
              opts.peerSessions = [&]() -> std::vector<Session *> {
                std::vector<Session *> peers;
                peers.reserve(connections.size());
                for (const auto &conn : connections) {
                  if (conn && isConnectionActive(*conn) &&
                      !conn->session->closed() &&
                      conn->session->phase() == Phase::Play) {
                    peers.push_back(conn->session.get());
                  }
                }
                return peers;
              };
            }
            if constexpr (requires { opts.onBeforeLoginComplete; }) {
              opts.onBeforeLoginComplete = [&](Session &s) -> bool {
                for (const auto &conn : connections) {
                  if (conn && conn->session.get() == &s)
                    return checkConnectionLogin(*conn);
                }
                return true;
              };
            }
            if constexpr (requires { opts.onCheckDuplicateUuid; }) {
              opts.onCheckDuplicateUuid = [&](const Uuid &u, Session *self) -> bool {
                const std::string targetUuid = PlayerListStore::formatUuid(u);
                for (auto &conn : connections) {
                  if (!conn || !isConnectionActive(*conn) ||
                      conn->session.get() == self || conn->session->closed()) {
                    continue;
                  }
                  const std::string existingUuid =
                      !isZeroUuidString(conn->playerUuidStr)
                          ? conn->playerUuidStr
                          : (isZeroUuid(conn->session->uuid())
                                 ? std::string{}
                                 : sessionUuidString(*conn->session));
                  if (!isZeroUuidString(existingUuid) &&
                      existingUuid == targetUuid) {
                    kickConnection(*conn, "You logged in from another location");
                  }
                }
                return true;
              };
            }
          };
          configureExtendedOptions(sessionOptions);
          if (worldSet) {
            int allocId = 1;
            for (const auto &level : worldSet->levels())
              if (level && level->world)
                allocId = std::max(allocId, level->world->nextEntityId);
            for (const auto &level : worldSet->levels())
              if (level && level->world)
                level->world->nextEntityId = allocId + 1;
            sessionOptions.playerId = allocId;
          } else {
            sessionOptions.playerId = world.allocateEntityId();
          }
          connections.push_back(std::make_shared<Connection>(
              std::move(socket), world, data, std::move(sessionOptions)));
          // Detach runs after removal from connections. Save after closing menus
          // and before Session releases its player, including during shutdown.
          connections.back()->session->setLeaveHandler(
              [owner = std::weak_ptr<Connection>(connections.back()),
               &saveConnectionPlayerDataOnDisconnect](Session &session) {
                if (auto conn = owner.lock();
                    conn && conn->session.get() == &session)
                  saveConnectionPlayerDataOnDisconnect(*conn);
              });
          connections.back()->progression.setAdvancementRegistry(
              &serverAdvancements);
          connections.back()->progression.setRecipeCatalog(
              &serverRecipeCatalog);
          connections.back()->session->setProgression(
              &connections.back()->progression);
          connections.back()->session->setGameMode(defaultGameMode);
          writer.add(connections.back()->transport);
          networkReader.add(connections.back()->transport);
          connections.back()->session->attachCommands(&commands, &commandContext);
          if (worldSet) {
            connections.back()->session->setWorldClockSource(
                worldSet->metadata().worldClocks,
                worldSet->metadata().gameRules.advanceTime);
            auto *session = connections.back()->session.get();
            session->setRespawnDimensionResolver(
                [&, session](std::string_view dimId)
                    -> std::optional<net::Session::RespawnDimensionTarget> {
                  DimensionLevel *targetLevel = worldSet->find(dimId);
                  if (!targetLevel || !targetLevel->world)
                    targetLevel = worldSet->overworld();
                  if (!targetLevel || !targetLevel->world)
                    return std::nullopt;
                  World *srcWorld = &session->world();
                  WorldChunkManager *srcMgr = nullptr;
                  for (const auto &lvl : worldSet->levels()) {
                    if (lvl && lvl->world.get() == srcWorld) {
                      srcMgr = lvl->chunkManager.get();
                      break;
                    }
                  }
                  WorldChunkManager *dstMgr = targetLevel->chunkManager.get();
                  return net::Session::RespawnDimensionTarget{
                      targetLevel->world.get(),
                      &targetLevel->stem,
                      [srcMgr, dstMgr, session, sessionIsSpectator, providesPlayerTicket](Vec3 targetPos) {
                        const auto pid =
                            static_cast<std::uint64_t>(session->playerId());
                        if (srcMgr)
                          (void)srcMgr->removePlayer(pid);
                        if (dstMgr) {
                          const ChunkTicketPos center{
                              static_cast<int>(std::floor(targetPos.x)) >> 4,
                              static_cast<int>(std::floor(targetPos.z)) >> 4};
                          (void)dstMgr->setPlayer(pid, providesPlayerTicket(session->gameMode()), center,
                                                  sessionIsSpectator(*session));
                          (void)dstMgr->pump();
                          session->setManagedResidencyProvider(
                              [dstMgr](int x, int z) {
                                return dstMgr->isManaged({x, z});
                              },
                              [dstMgr]() { return dstMgr->managedChunks(); },
                              /*syncImmediately=*/false);
                        } else {
                          session->setManagedResidencyProvider(
                              {}, {}, /*syncImmediately=*/false);
                        }
                      }};
                });
          }
          if (primaryTicketedLevel && primaryTicketedLevel->chunkManager) {
            auto *manager = primaryTicketedLevel->chunkManager.get();
            auto *session = connections.back()->session.get();
            session->setManagedResidencyProvider(
                [manager](int x, int z) {
                  return manager->isManaged({x, z});
                },
                [manager]() {
                  return manager->managedChunks();
                });
          }
        }
      }
      for (auto &c : connections)
        if (c && isConnectionActive(*c) && !c->session->closed())
          networkReader.drain(*c);
      for (auto &c : connections) {
        if (c && isConnectionActive(*c)) {
          if (checkConnectionLogin(*c))
            loadConnectionPlayerDataOnJoin(*c);
        }
        flushConnection(c);
      }
      for (const auto &connection : connections) {
        if (!connection->session)
          continue;
        const bool present = providesPlayerTicket(connection->session->gameMode()) && ticketPlayerDemandActive(
            connection->session->phase() == Phase::Play,
            connection->transport->dead.load(std::memory_order_acquire),
            connection->transport->closing.load(std::memory_order_acquire),
            connection->session->closed());
        const auto position = connection->session->playerPosition();
        const ChunkTicketPos center{
            static_cast<int>(std::floor(position.x)) >> 4,
            static_cast<int>(std::floor(position.z)) >> 4};
        const auto pid = static_cast<std::uint64_t>(connection->session->playerId());
        const bool spectator = sessionIsSpectator(*connection->session);
        if (worldSet) {
          for (const auto &level : worldSet->levels()) {
            if (!level->chunkManager)
              continue;
            if (level->world.get() == &connection->session->world())
              (void)level->chunkManager->setPlayer(pid, present, center,
                                                   spectator);
            else
              (void)level->chunkManager->removePlayer(pid);
          }
          if (present && !prewarmTickets.empty() && primaryTicketedLevel &&
              primaryTicketedLevel->chunkManager) {
            for (const ChunkTicketPos &cp : prewarmTickets)
              (void)primaryTicketedLevel->chunkManager->setForced(cp, false);
            prewarmTickets.clear();
          }
        } else {
          const bool active =
              present && !(spectator && !world.rules.spectatorsGenerateChunks);
          (void)ticketSources.setPlayer(pid, active, center);
        }
      }
      // One bounded pump per socket iteration keeps completed I/O and
      // a large frozen-world ticket-removal queue moving without doing work
      // once per connection. Held autosave remains server-tick-only.
      if (worldSet) {
        worldSet->pumpAll();
        for (auto &c : connections)
          if (isConnectionActive(*c))
            flushConnection(c);
      }
      // Two-phase removal: never invoke detachConnection() inside std::erase_if(),
      // because detachFromWorld() fires world observers (e.g. entityRemovedObserver)
      // that iterate `connections` while std::remove_if has left moved-from nullptr
      // slots in the vector.
      std::vector<std::shared_ptr<Connection>> toDetach;
      std::erase_if(connections, [&](const auto &c) {
        if (!c)
          return true;
        const bool remove =
            c->transport->dead.load(std::memory_order_acquire) ||
            (c->transport->closing.load(std::memory_order_acquire) &&
             c->transport->flushed.load(std::memory_order_acquire));
        if (remove)
          toDetach.push_back(c);
        return remove;
      });
      for (auto &c : toDetach)
        detachConnection(*c);
      auto now = std::chrono::steady_clock::now();
      const auto syncTickState = [&]() {
        const bool stateChanged = tickRate.stateRevision() != tickStateRevision;
        const bool stepChanged = tickRate.stepRevision() != tickStepRevision;
        if (!stateChanged && !stepChanged)
          return;
        tickStateRevision = tickRate.stateRevision();
        tickStepRevision = tickRate.stepRevision();
        const auto targetInterval =
            std::chrono::nanoseconds(tickRate.nanosecondsPerTick());
        if (stateChanged && !tickRate.isSprinting())
          tickClock.onTickRateChanged(now, targetInterval);
        if (stateChanged) {
          // Matches 26.1 MinecraftServer.onTickRateChanged (MinecraftServer.java:1077-1082):
          // shorten remaining autosave countdown whenever a lower tick rate reduces the interval.
          const int newAutosaveInterval = computeNextAutosaveInterval();
          if (newAutosaveInterval < ticksUntilAutosave)
            ticksUntilAutosave = newAutosaveInterval;
        }
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            if (stateChanged)
              c->session->sendTickingState(tickRate);
            if (stepChanged)
              c->session->sendTickingStep(tickRate);
            flushConnection(c);
          }
      };
      // Sync command-driven /tick rate|freeze|step updates before tickRate.tick()
      // decrements the step budget, matching vanilla ServerTickRateManager.
      syncTickState();
      // Matches 26.1 MinecraftServer.runServer (MinecraftServer.java:764-789):
      // a sprinting iteration ticks immediately and resets both nextTick and
      // lastOverloadWarning; otherwise advance nextTick by one tick interval
      // so slow spikes accumulate catch-up debt (average 20 TPS) and only skip
      // ahead when > (1s + 20 * tickNanos) behind after the warning cooldown.
      bool sprintingThisIteration = false;
      if (tickRate.isSprinting() && tickRate.checkShouldSprintThisTick(now)) {
        sprintingThisIteration = true;
        tickClock.onSprintTick(now);
      }
      if (tickClock.isTickDue(now)) {
        const auto tickStart = now;
        if (!sprintingThisIteration) {
          const auto pace = tickClock.onNormalTickStart(
              now, std::chrono::nanoseconds(tickRate.nanosecondsPerTick()));
          if (pace.overloaded) {
            const std::string warnMsg =
                "Can't keep up! Is the server overloaded? Running " +
                std::to_string(pace.behindMs) + "ms or " +
                std::to_string(pace.behindTicks) + " ticks behind";
            if (serverLogger)
              serverLogger->warn("Server thread", warnMsg);
            else
              std::cout << warnMsg << std::endl;
          }
        }
        watchdog.beginTick(tickStart, tickClock.nextTick(), ticks,
                           static_cast<int>(connections.size()),
                           static_cast<double>(tickRate.nanosecondsPerTick()) /
                               1.0e6);
        // Matches 26.1 MinecraftServer.tickServer pause-when-empty-seconds (MinecraftServer.java:992-1009):
        // skip world/dimension ticks and regular autosave countdown once empty for threshold ticks,
        // saving dirty chunks/metadata on pause entry while keeping connections/console responsive.
        const std::int64_t emptyTickThreshold =
            (maxTicks == 0 && pauseWhenEmptySeconds > 0)
                ? static_cast<std::int64_t>(pauseWhenEmptySeconds) * 20LL
                : 0LL;
        bool pausedWhenEmpty = false;
        if (emptyTickThreshold > 0) {
          if (countPlayPlayers() == 0 && !tickRate.isSprinting()
#ifdef TUFF_CARPET
              && carpet::fakeCount(commandContext) == 0
#endif
          ) {
            if (emptyTicks <= emptyTickThreshold)
              ++emptyTicks;
          } else {
            emptyTicks = 0;
          }
          if (emptyTicks >= emptyTickThreshold) {
            pausedWhenEmpty = true;
            if (emptyTicks == emptyTickThreshold) {
              const std::string pauseMsg =
                  "Server empty for " + std::to_string(pauseWhenEmptySeconds) +
                  " seconds, pausing";
              if (serverLogger)
                serverLogger->info("Server thread", pauseMsg);
              else
                std::cout << pauseMsg << std::endl;
              ticksUntilAutosave = computeNextAutosaveInterval();
              saveAllWorldAndPlayerData(false, false);
            }
            for (auto &c : connections) {
              if (isConnectionActive(*c)) {
                c->session->tick();
                if (checkConnectionLogin(*c))
                  loadConnectionPlayerDataOnJoin(*c);
                flushConnection(c);
              }
            }
            if (countPlayPlayers() > 0)
              emptyTicks = 0;
            watchdog.endTick(
                tickClock.nextTick(), ticks, static_cast<int>(connections.size()),
                static_cast<double>(tickRate.nanosecondsPerTick()) / 1.0e6);
          }
        } else {
          emptyTicks = 0;
        }
        if (!pausedWhenEmpty) {
        tickRate.tick();
        if (tickRate.runsNormally() &&
            world.findFunctionTag("minecraft:tick") != nullptr &&
            world.observers().functionExecutor) {
          (void)world.observers().functionExecutor(world, "minecraft:tick",
                                                   true);
        }
        if (worldSet) {
          worldSet->tick(tickRate.runsNormally(), true);
        } else {
          world.tick(tickRate.runsNormally());
        }
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            c->session->tick();
            if (checkConnectionLogin(*c))
              loadConnectionPlayerDataOnJoin(*c);
            if (isConnectionActive(*c) && !c->session->closed() &&
                c->session->phase() == Phase::Play) {
              if (auto player = c->session->playerEntity()) {
                bool activeNow = false;
                if (!c->hasActivitySnapshot) {
                  c->hasActivitySnapshot = true;
                  activeNow = true;
                } else if (player->position.x != c->lastActivityPos.x ||
                           player->position.y != c->lastActivityPos.y ||
                           player->position.z != c->lastActivityPos.z ||
                           player->yaw != c->lastActivityYaw ||
                           player->pitch != c->lastActivityPitch ||
                           player->selectedSlot != c->lastActivitySlot ||
                           c->session->openContainerId() !=
                               c->lastActivityContainerId ||
                           player->isShiftKeyDown() != c->lastActivitySneaking ||
                           player->isSprinting() != c->lastActivitySprinting ||
                           player->isUsingItem() ||
                           player->inventory != c->lastActivityInventory) {
                  activeNow = true;
                }
                if (activeNow) {
                  c->lastActionWall = now;
                  c->lastActivityPos = player->position;
                  c->lastActivityYaw = player->yaw;
                  c->lastActivityPitch = player->pitch;
                  c->lastActivitySlot = player->selectedSlot;
                  c->lastActivityContainerId = c->session->openContainerId();
                  c->lastActivitySneaking = player->isShiftKeyDown();
                  c->lastActivitySprinting = player->isSprinting();
                  c->lastActivityInventory = player->inventory;
                } else if (playerIdleTimeoutMinutes > 0 &&
                           now - c->lastActionWall >
                               std::chrono::minutes(playerIdleTimeoutMinutes)) {
                  kickConnection(*c, "You have been idle for too long!");
                  continue;
                }
                // Session::tick already runs progression_->onTick once per
                // server tick (including while /tick freeze holds gameTime
                // constant, matching ServerGamePacketListenerImpl.tickPlayer).
                // Drain pending advancement rewards/announcements here.
                {
                  const int rewardXp = c->progression.takePendingRewardExperience();
                  if (rewardXp > 0)
                    player->giveExperiencePoints(rewardXp);
                  for (const std::string &fnId :
                       c->progression.takePendingRewardFunctions()) {
                    if (c->session->world().observers().functionExecutor) {
                      (void)c->session->world().observers().functionExecutor(
                          c->session->world(), fnId, false);
                    }
                  }
                  for (const tuff::adv::AdvancementDefinition &ann :
                       c->progression.takePendingAnnouncements()) {
                    if (!showAdvancementsRule() || !ann.display)
                      continue;
                    std::string key = "chat.type.advancement.task";
                    if (ann.display->frame == AdvancementFrame::Challenge)
                      key = "chat.type.advancement.challenge";
                    else if (ann.display->frame == AdvancementFrame::Goal)
                      key = "chat.type.advancement.goal";
                    const command::Message msg{
                        key, {player->username, ann.display->title}, false, true};
                    for (auto &peer : connections) {
                      if (isConnectionActive(*peer) && !peer->session->closed() &&
                          peer->session->phase() == Phase::Play) {
                        peer->session->sendCommandMessage(msg);
                        flushConnection(peer);
                      }
                    }
                  }
                  sendProgressionFrames(
                      *c, c->progression.flushDirtyFrames(
                              data, showAdvancementsRule()));
                }
              }
            }
            flushIfBurst(c);
          }
        // Matches 26.1 MinecraftServer.tickServer / autoSave (MinecraftServer.java:1019-1022,
        // 1048-1056, 1064-1081): periodic autosave counts down ticksUntilAutosave, resets
        // from computeNextAutosaveInterval(), and runs even under /save-off so player data,
        // metadata, and POI flushes persist while terrain writes obey level.noSave.
        --ticksUntilAutosave;
        if (ticksUntilAutosave <= 0) {
          ticksUntilAutosave = computeNextAutosaveInterval();
          saveAllWorldAndPlayerData(false, false);
        }
        if (tickRate.runsNormally()) {
          if (worldSet) {
            for (const auto &level : worldSet->levels())
              level->world->log.clear();
          } else {
            world.log.clear();
          }
        }
        const auto tickEnd = std::chrono::steady_clock::now();
        if (sprintingThisIteration)
          tickRate.endTickWork(tickEnd);
        const auto tickNanos =
            std::chrono::duration_cast<std::chrono::nanoseconds>(tickEnd -
                                                                 tickStart)
                .count();
        const double milliseconds =
            std::chrono::duration<double, std::milli>(tickEnd - tickStart)
                .count();
        totalTickMilliseconds += milliseconds;
        maxTickMilliseconds = std::max(maxTickMilliseconds, milliseconds);
        const auto timingReport = timingWindow.record(tickEnd, milliseconds);
        // MinecraftServer.tickServer "tallying": 100-sample ring plus the average
        // over min(100, tickCount) samples used by /tick query.
        ++tickCount;
        const auto index = static_cast<std::size_t>(tickCount % 100);
        aggregatedTickNanos -= tickTimes[index];
        aggregatedTickNanos += tickNanos;
        tickTimes[index] = tickNanos;
        commandContext.averageTickTimeNanos =
            aggregatedTickNanos /
            std::min<std::int64_t>(100, std::max<std::int64_t>(tickCount, 1));
        commandContext.tickTimes = tickTimes;
#ifdef TUFF_CARPET
        carpet::monitorTick(commandContext, [&](std::string_view name, std::string_view text) {
          for (auto &c : connections)
            if (isConnectionActive(*c) && !c->session->closed() &&
                c->session->phase() == Phase::Play && c->session->username() == name) {
              c->session->sendSystemChat(text);
              break;
            }
        });
        carpet::monitor::flushEvents([&](std::string_view name, const nbt::Tag &line) {
          for (auto &c : connections)
            if (isConnectionActive(*c) && !c->session->closed() &&
                c->session->phase() == Phase::Play && c->session->username() == name) {
              c->session->sendSystemComponent(line);
              break;
            }
        });
        carpet::monitor::flushHud([&](std::string_view name, std::string_view text) {
          for (auto &c : connections)
            if (isConnectionActive(*c) && !c->session->closed() &&
                c->session->phase() == Phase::Play && c->session->username() == name) {
              c->session->sendCarpetFooter(nbt::Tag::makeString(text));
              break;
            }
        });
#endif
        if (worldSet && worldSet->cleanupManager()) {
          worldSet->cleanupManager()->recordExternalTickTimeMs(milliseconds);
        } else if (world.cleanupManager()) {
          world.cleanupManager()->recordExternalTickTimeMs(milliseconds);
        }
        // Sent after this tick's simulation and connection synchronization.
        // Idle waiting, socket IO outside the tick and this display are
        // excluded.
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            if (timingReport && tickReportEnabled)
              c->session->sendTickTime(timingReport->milliseconds, world.gameTime(), timingReport->ticks);
            flushConnection(c);
          }
        ++ticks;
        if (ticks == 1 || ticks % 100 == 0)
          std::cout << "TICK tick=" << world.gameTime() << " ms=" << std::fixed
                    << std::setprecision(3) << milliseconds
                    << " entities=" << world.entities.size()
                    << " scheduled=" << world.scheduledTickCount()
                    << " moving_pistons=" << world.pistonEntityCount()
                    << " tick_rate=" << std::setprecision(1)
                    << tickRate.tickrate()
                    << (tickRate.isFrozen() ? " frozen" : "")
                    << std::endl;
        watchdog.endTick(tickClock.nextTick(), ticks,
                         static_cast<int>(connections.size()),
                         static_cast<double>(tickRate.nanosecondsPerTick()) /
                             1.0e6);
        }
      }
      // ServerTickRateManager.updateStateToClients / updateStepTicks: also flush
      // state changes triggered at sprint completion (e.g. restoring frozen).
      syncTickState();
      // ServerTickRateManager.finishTickSprint reporting.
      if (const auto report = tickRate.takeSprintReport()) {
        std::ostringstream text;
        text.imbue(std::locale::classic());
        text << std::fixed << std::setprecision(2)
             << report->millisecondsPerTick;
        std::cout << "SPRINT ticks_per_second=" << report->ticksPerSecond
                  << " ms_per_tick=" << text.str()
                  << std::endl;
        for (auto &c : connections)
          if (isConnectionActive(*c)) {
            c->session->sendCommandMessage(
                command::Message{"commands.tick.sprint.report",
                                 {std::to_string(report->ticksPerSecond),
                                  text.str()},
                                 false, true});
            flushConnection(c);
          }
      }
    }
    // Stop watchdog and console reader immediately before graceful shutdown so
    // neither can abort or block world saving / session.lock release.
    watchdog.stop();
    console.stop();
    // Graceful shutdown: in Dedicated mode send vanilla shutdown disconnect first,
    // routing through Session::disconnect -> detachFromWorld (close menus, save
    // once via onSessionLeave, then detach) and skipping disk writes in read-only mode.
    if (dedicatedMode) {
      if (serverLogger)
        serverLogger->info("Server thread", "Stopping server");
      for (auto &c : connections) {
        if (c && isConnectionActive(*c)) {
          kickConnection(*c, "multiplayer.disconnect.server_shutdown");
        }
      }
    }
    {
      auto remaining = std::exchange(connections, {});
      for (auto &c : remaining)
        if (c)
          detachConnection(*c);
    }
    retryPendingDisconnectSaves();
    bool shutdownPlayersSaved = true;
#ifdef TUFF_CARPET
    shutdownPlayersSaved = fakeInventories.saveAll(commandContext);
#endif
    if (worldSet && !readOnlyMode) {
      if (!prewarmTickets.empty() && primaryTicketedLevel &&
          primaryTicketedLevel->chunkManager) {
        for (const ChunkTicketPos &cp : prewarmTickets)
          (void)primaryTicketedLevel->chunkManager->setForced(cp, false);
        prewarmTickets.clear();
      }
      bool allComplete = true;
      bool allWorkersStopped = true;
      std::size_t totalSaved = 0;
      std::size_t totalUnsaved = 0;
      ChunkGenerationStats totalGeneration;
      for (const auto &level : worldSet->levels()) {
        if (!level->chunkManager)
          continue;
        ChunkShutdownResult shutdown = level->chunkManager->close();
        const ChunkGenerationStats generation =
            level->chunkManager->generationStats();
        totalGeneration.requested += generation.requested;
        totalGeneration.completed += generation.completed;
        totalGeneration.failed += generation.failed;
        totalGeneration.bufferRequests += generation.bufferRequests;
        totalGeneration.bufferCompleted += generation.bufferCompleted;
        totalGeneration.evicted += generation.evicted;
        allComplete = allComplete && shutdown.complete;
        allWorkersStopped = allWorkersStopped && shutdown.workerStopped;
        totalSaved += shutdown.savedChunks.size();
        totalUnsaved += shutdown.unsavedChunks.size();
        if (!shutdown.fatalError.empty())
          std::cerr << "TICKETED_WORLD_FATAL [" << level->stem.id << "] "
                    << shutdown.fatalError << std::endl;
        for (const ChunkShutdownIssue &issue : shutdown.unsavedChunks)
          std::cerr << "UNSAVED_CHUNK [" << level->stem.id << "] "
                    << issue.position.x << " " << issue.position.z
                    << " dirty=" << issue.dirtyVersion
                    << " saved=" << issue.savedDirtyVersion
                    << " error=" << issue.error << std::endl;
      }
      std::cout << "TICKETED_WORLD_CLOSED complete=" << (allComplete ? 1 : 0)
                << " saved=" << totalSaved << " unsaved=" << totalUnsaved
                << " worker_stopped=" << (allWorkersStopped ? 1 : 0)
                << " resident_installs=" << ticketedInstalls << std::endl;
      std::cout << "TICKETED_WORLDGEN_STATS requested="
                << totalGeneration.requested
                << " generated=" << totalGeneration.completed
                << " failed=" << totalGeneration.failed
                << " buffer_requests=" << totalGeneration.bufferRequests
                << " buffer_generated=" << totalGeneration.bufferCompleted
                << " evicted=" << totalGeneration.evicted << std::endl;
      if (!allComplete)
        return 1;
      // Terrain has settled under the same world lock. Metadata and tickets
      // follow as separate observable files; no cross-file crash transaction
      // is claimed.
      WorldMetadata &meta = worldSet->metadata();
      std::optional<std::int64_t> initialTime;
      if (const nbt::Tag *dataTag = meta.levelRoot.value.get("Data");
          dataTag && dataTag->isCompound()) {
        if (const nbt::Tag *timeTag = dataTag->get("Time");
            timeTag && timeTag->isInteger()) {
          initialTime = timeTag->asNumber();
        }
      }
      if (!initialTime.has_value() || meta.gameTime != *initialTime) {
        setWorldMetadataTime(meta, meta.gameTime);
        metadataDirty = true;
      }
      {
        const auto &w = worldSet->sharedWeather();
        if (w.clearWeatherTime != initialClearWeatherTime ||
            w.rainTime != initialRainTime ||
            w.thunderTime != initialThunderTime ||
            w.raining != initialRain ||
            w.thundering != initialThunder) {
          setWorldMetadataWeather(meta, w.clearWeatherTime, w.rainTime,
                                  w.thunderTime, w.raining, w.thundering);
          metadataDirty = true;
        }
      }
      if (meta.difficulty != initialDifficulty) {
        setWorldMetadataDifficulty(meta, meta.difficulty);
        metadataDirty = true;
      }
      bool metadataSaved = false;
      if (metadataDirty) {
        saveWorldMetadata(ticketedWorldPath, meta);
        metadataSaved = true;
      }
      bool gameRulesSaved = false;
      if (gameRulesDirty) {
        saveWorldGameRules(ticketedWorldPath, meta.gameRules);
        gameRulesSaved = true;
      }
      const bool clocksSaved = meta.worldClocks.saveIfDirty(
          ticketedWorldPath / "data" / "minecraft" / "world_clocks.dat");
      const auto sameTickets = [](const auto &left, const auto &right) {
        if (left.size() != right.size())
          return false;
        for (std::size_t i = 0; i < left.size(); ++i) {
          const auto &a = left[i];
          const auto &b = right[i];
          if (a.x != b.x || a.z != b.z || a.type != b.type ||
              a.level != b.level || a.ticksLeft != b.ticksLeft)
            return false;
        }
        return true;
      };
      bool ticketsChanged = false;
      for (const auto &level : worldSet->levels()) {
        if (!level->chunkManager)
          continue;
        const auto tickets = level->chunkManager->ticketSources()
                                 .tickets()
                                 .storage()
                                 .persistentTickets();
        std::vector<PersistentTicketRecord> ticketRecords;
        ticketRecords.reserve(tickets.size());
        for (const auto &[position, ticket] : tickets)
          if (ticket.type().persist())
            ticketRecords.push_back({position.x, position.z,
                                     std::string(ticket.type().name),
                                     ticket.level(), ticket.ticksLeft()});
        std::sort(ticketRecords.begin(), ticketRecords.end(), ticketRecordLess);
        const auto ticketPath = ticketDataPath(level->regionDirectory);
        const bool noTicketFile = !std::filesystem::exists(ticketPath);
        const bool levelChanged =
            !(noTicketFile && ticketRecords.empty()) &&
            !sameTickets(level->initialTickets, ticketRecords);
        if (levelChanged &&
            (!ticketRecords.empty() || std::filesystem::exists(ticketPath))) {
          savePersistentTickets(ticketPath, ticketRecords);
        }
        ticketsChanged = ticketsChanged || levelChanged;
      }
      worldSet->saveMetadataAndTickets();
      std::cout << "TICKETED_METADATA_SAVED metadata="
                << (metadataSaved ? 1 : 0)
                << " tickets=" << (ticketsChanged ? 1 : 0)
                << " clocks=" << (clocksSaved ? 1 : 0)
                << " gamerules=" << (gameRulesSaved ? 1 : 0) << std::endl;
    }
    commandBlockBinding.clear();
    teardown.detach();
    networkReader.stop();
    writer.stop();
    std::cout << "STOPPED ticks=" << ticks
              << " mean_ms=" << (ticks ? totalTickMilliseconds / ticks : 0)
              << " max_ms=" << maxTickMilliseconds
              << " backpressure_disconnects=" << writer.backpressureDisconnects() << '\n';
    // NetworkWriter holds only ConnectionTransport handles until its final join;
    // all Sessions were already detached and cleared on the main/world thread.
    return shutdownPlayersSaved ? 0 : 1;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

#ifdef _WIN32
// Preserve Chinese schematic paths regardless of the active ANSI code page.
int wmain(int argc, wchar_t **argv) {
  std::vector<std::string> utf8Args;
  utf8Args.reserve(argc);
  for (int i = 0; i < argc; ++i) {
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
                                   nullptr, 0, nullptr, nullptr);
    if (!size)
      return 1;
    std::string value(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
                        value.data(), size, nullptr, nullptr);
    value.pop_back();
    utf8Args.push_back(std::move(value));
  }
  std::vector<char *> pointers;
  for (auto &value : utf8Args)
    pointers.push_back(value.data());
  return runServer(argc, pointers.data());
}
#else
int main(int argc, char **argv) { return runServer(argc, argv); }
#endif
