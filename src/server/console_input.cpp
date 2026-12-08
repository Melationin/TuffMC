#include "tuff/server/console_input.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <utility>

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
#include <cerrno>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace tuff::server {

#ifndef _WIN32
struct ServerConsole::TermiosState {
  struct termios orig {};
  int fd = -1;
  bool active = false;
};
#endif

namespace {

std::size_t prevUtf8Boundary(std::string_view sv, std::size_t pos) noexcept {
  if (pos == 0)
    return 0;
  std::size_t p = pos - 1;
  while (p > 0 && (static_cast<unsigned char>(sv[p]) & 0xC0) == 0x80)
    --p;
  return p;
}

std::size_t nextUtf8Boundary(std::string_view sv, std::size_t pos) noexcept {
  if (pos >= sv.size())
    return sv.size();
  std::size_t p = pos + 1;
  while (p < sv.size() && (static_cast<unsigned char>(sv[p]) & 0xC0) == 0x80)
    ++p;
  return p;
}

std::size_t utf8CodepointCount(std::string_view sv) noexcept {
  std::size_t count = 0;
  for (unsigned char c : sv) {
    if ((c & 0xC0) != 0x80)
      ++count;
  }
  return count;
}

std::string longestCommonPrefix(const std::vector<std::string> &items) {
  if (items.empty())
    return {};
  std::string prefix = items.front();
  for (std::size_t i = 1; i < items.size(); ++i) {
    std::size_t len = 0;
    const std::size_t limit = std::min(prefix.size(), items[i].size());
    while (len < limit && prefix[len] == items[i][len])
      ++len;
    prefix.resize(len);
    if (prefix.empty())
      break;
  }
  return prefix;
}

#ifdef _WIN32
std::string utf16CharToUtf8(wchar_t wc) {
  if (wc == 0)
    return {};
  char buf[8]{};
  const int n = WideCharToMultiByte(CP_UTF8, 0, &wc, 1, buf, sizeof(buf),
                                    nullptr, nullptr);
  if (n <= 0)
    return {};
  return std::string(buf, static_cast<std::size_t>(n));
}
#endif

} // namespace

bool ServerConsole::isStdinTty() noexcept {
#ifdef _WIN32
  return _isatty(_fileno(stdin)) != 0;
#else
  return ::isatty(STDIN_FILENO) != 0;
#endif
}

bool ServerConsole::isStdoutTty() noexcept {
#ifdef _WIN32
  return _isatty(_fileno(stdout)) != 0;
#else
  return ::isatty(STDOUT_FILENO) != 0;
#endif
}

ServerConsole::ServerConsole(ConsoleOptions options)
    : options_(std::move(options)) {
#ifdef _WIN32
  inputFd_ = _fileno(stdin);
  outputFd_ = _fileno(stdout);
  HANDLE hIn = options_.winInputHandle
                   ? static_cast<HANDLE>(options_.winInputHandle)
                   : GetStdHandle(STD_INPUT_HANDLE);
  HANDLE hOut = options_.winOutputHandle
                    ? static_cast<HANDLE>(options_.winOutputHandle)
                    : GetStdHandle(STD_OUTPUT_HANDLE);
  inputHandle_ = hIn;
  outputHandle_ = hOut;
  DWORD tmpMode = 0;
  const bool inIsTty = options_.winInputHandle
                           ? (hIn != INVALID_HANDLE_VALUE && hIn != nullptr &&
                              GetConsoleMode(hIn, &tmpMode) != 0)
                           : isStdinTty();
  const bool outIsTty = options_.winOutputHandle
                            ? (hOut != INVALID_HANDLE_VALUE &&
                               hOut != nullptr &&
                               GetConsoleMode(hOut, &tmpMode) != 0)
                            : isStdoutTty();
  switch (options_.lineEditing) {
  case LineEditingMode::Off:
    ttyMode_ = false;
    break;
  case LineEditingMode::On:
    ttyMode_ = inIsTty;
    break;
  case LineEditingMode::Auto:
    ttyMode_ = inIsTty && outIsTty;
    break;
  }
#else
  inputFd_ = options_.posixInputFd >= 0 ? options_.posixInputFd : STDIN_FILENO;
  outputFd_ =
      options_.posixOutputFd >= 0 ? options_.posixOutputFd : STDOUT_FILENO;
  switch (options_.lineEditing) {
  case LineEditingMode::Off:
    ttyMode_ = false;
    break;
  case LineEditingMode::On:
    ttyMode_ = (::isatty(inputFd_) != 0);
    break;
  case LineEditingMode::Auto:
    ttyMode_ = (::isatty(inputFd_) != 0) && (::isatty(outputFd_) != 0);
    break;
  }
#endif
  loadHistory();
  if (options_.autoStart)
    start();
}

ServerConsole::~ServerConsole() {
  stop();
#ifndef _WIN32
  delete savedTermios_;
  savedTermios_ = nullptr;
#endif
}

void ServerConsole::start() {
  bool expected = false;
  if (!started_.compare_exchange_strong(expected, true,
                                        std::memory_order_acq_rel)) {
    return;
  }
  stopping_.store(false, std::memory_order_release);
#ifndef _WIN32
  if (::pipe(wakePipe_) != 0) {
    wakePipe_[0] = wakePipe_[1] = -1;
  }
  if (ttyMode_) {
    struct termios raw {};
    if (::tcgetattr(inputFd_, &raw) == 0) {
      if (!savedTermios_)
        savedTermios_ = new TermiosState();
      savedTermios_->orig = raw;
      savedTermios_->fd = inputFd_;
      savedTermios_->active = true;
      raw.c_iflag &= ~static_cast<tcflag_t>(IXON | ICRNL);
      raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO | IEXTEN | ISIG);
      raw.c_cc[VMIN] = 1;
      raw.c_cc[VTIME] = 0;
      if (::tcsetattr(inputFd_, TCSANOW, &raw) != 0) {
        savedTermios_->active = false;
        ttyMode_ = false;
      }
    } else {
      ttyMode_ = false;
    }
  }
#else
  stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#endif
  running_.store(true, std::memory_order_release);
  worker_ = std::thread([this] { run(); });
}

void ServerConsole::stop() noexcept {
  stopping_.store(true, std::memory_order_release);
#ifndef _WIN32
  if (wakePipe_[1] >= 0) {
    const char wake = 1;
    while (::write(wakePipe_[1], &wake, 1) < 0 && errno == EINTR) {
    }
  }
#else
  if (stopEvent_ != nullptr) {
    (void)SetEvent(static_cast<HANDLE>(stopEvent_));
  }
  {
    std::lock_guard<std::mutex> lock(winThreadMutex_);
    if (workerThreadHandle_ != nullptr) {
      (void)CancelSynchronousIo(static_cast<HANDLE>(workerThreadHandle_));
    }
  }
  HANDLE hIn = static_cast<HANDLE>(inputHandle_);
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
  if (savedTermios_ && savedTermios_->active) {
    (void)::tcsetattr(savedTermios_->fd, TCSANOW, &savedTermios_->orig);
    savedTermios_->active = false;
  }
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
    (void)CloseHandle(static_cast<HANDLE>(stopEvent_));
    stopEvent_ = nullptr;
  }
#endif
  running_.store(false, std::memory_order_release);
  if (historyDirty_)
    saveHistory();
}

bool ServerConsole::next(std::string &line) {
  std::lock_guard<std::mutex> lock(queueMutex_);
  if (pending_.empty())
    return false;
  line = std::move(pending_.front());
  pending_.pop_front();
  return true;
}

void ServerConsole::pushCompletedLine(std::string line) {
  if (line.empty())
    return;
  addHistoryEntry(line);
  {
    std::lock_guard<std::mutex> lock(queueMutex_);
    pending_.push_back(line);
  }
  if (options_.onLine)
    options_.onLine(line);
}

void ServerConsole::loadHistory() {
  if (options_.historyFile.empty())
    return;
  std::ifstream in(options_.historyFile);
  if (!in)
    return;
  std::string line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
      line.pop_back();
    if (!line.empty())
      history_.push_back(std::move(line));
  }
  if (options_.maxHistory > 0 && history_.size() > options_.maxHistory) {
    history_.erase(
        history_.begin(),
        history_.begin() +
            static_cast<std::ptrdiff_t>(history_.size() - options_.maxHistory));
  }
  historyIndex_ = history_.size();
}

void ServerConsole::saveHistory() const {
  if (options_.historyFile.empty())
    return;
  std::error_code ec;
  const auto parent = options_.historyFile.parent_path();
  if (!parent.empty())
    std::filesystem::create_directories(parent, ec);
  std::vector<std::string> copy;
  {
    std::lock_guard<std::mutex> lock(ioMutex_);
    copy = history_;
  }
  const std::filesystem::path tmp =
      options_.historyFile.parent_path() /
      (options_.historyFile.filename().string() + ".tmp");
  std::ofstream out(tmp, std::ios::trunc);
  if (!out)
    return;
  for (const auto &item : copy)
    out << item << '\n';
  out.flush();
  out.close();
  std::filesystem::rename(tmp, options_.historyFile, ec);
  if (ec)
    std::filesystem::remove(tmp, ec);
}

void ServerConsole::addHistoryEntry(const std::string &line) {
  if (line.empty())
    return;
  std::lock_guard<std::mutex> lock(ioMutex_);
  if (history_.empty() || history_.back() != line) {
    history_.push_back(line);
    if (options_.maxHistory > 0 && history_.size() > options_.maxHistory) {
      history_.erase(history_.begin());
    }
    historyDirty_ = true;
  }
  historyIndex_ = history_.size();
  draftInput_.clear();
}

std::vector<std::string> ServerConsole::historySnapshot() const {
  std::lock_guard<std::mutex> lock(ioMutex_);
  return history_;
}

void ServerConsole::writeOutputRaw(std::string_view text) {
  if (text.empty())
    return;
#ifdef _WIN32
  if (options_.winOutputHandle != nullptr) {
    HANDLE hOut = static_cast<HANDLE>(outputHandle_);
    std::size_t offset = 0;
    while (offset < text.size()) {
      DWORD written = 0;
      const DWORD chunk = static_cast<DWORD>(
          std::min<std::size_t>(text.size() - offset, 65536u));
      if (!WriteFile(hOut, text.data() + offset, chunk, &written, nullptr) ||
          written == 0) {
        break;
      }
      offset += static_cast<std::size_t>(written);
    }
  } else {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
  }
#else
  std::size_t offset = 0;
  while (offset < text.size()) {
    const ssize_t n =
        ::write(outputFd_, text.data() + offset, text.size() - offset);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    offset += static_cast<std::size_t>(n);
  }
#endif
}

void ServerConsole::clearPromptLocked() {
  if (!promptVisible_)
    return;
  writeOutputRaw("\r\x1b[2K");
}

void ServerConsole::redrawPromptLocked() {
  std::string frame;
  frame.reserve(options_.prompt.size() + currentInput_.size() + 32);
  frame.append("\r\x1b[2K");
  frame.append(options_.prompt);
  frame.append(currentInput_);
  if (cursorPos_ < currentInput_.size()) {
    const std::size_t tailCols = utf8CodepointCount(
        std::string_view(currentInput_).substr(cursorPos_));
    if (tailCols > 0) {
      frame.append("\x1b[");
      frame.append(std::to_string(tailCols));
      frame.push_back('D');
    }
  }
  writeOutputRaw(frame);
  promptVisible_ = true;
}

void ServerConsole::printLogLine(std::string_view formattedLine) {
  std::lock_guard<std::mutex> lock(ioMutex_);
  const bool endsWithNl =
      !formattedLine.empty() && formattedLine.back() == '\n';
  if (ttyMode_ && promptVisible_) {
    clearPromptLocked();
    writeOutputRaw(formattedLine);
    if (!endsWithNl)
      writeOutputRaw("\n");
    redrawPromptLocked();
  } else {
    writeOutputRaw(formattedLine);
    if (!endsWithNl)
      writeOutputRaw("\n");
  }
}

void ServerConsole::handleTabLocked() {
  if (!options_.tabCompleter)
    return;
  const std::string bufCopy = currentInput_;
  const std::size_t posCopy = cursorPos_;
  const auto completer = options_.tabCompleter;

  ioMutex_.unlock();
  std::vector<std::string> candidates = completer(bufCopy, posCopy);
  ioMutex_.lock();

  if (candidates.empty())
    return;

  // Replace the token ending at cursorPos_ (standard Brigadier behavior).
  std::size_t tokenStart = posCopy;
  while (tokenStart > 0 && bufCopy[tokenStart - 1] != ' ')
    --tokenStart;
  const std::string prefix = bufCopy.substr(tokenStart, posCopy - tokenStart);

  if (candidates.size() == 1) {
    const std::string &only = candidates.front();
    currentInput_.replace(tokenStart, posCopy - tokenStart, only);
    cursorPos_ = tokenStart + only.size();
    redrawPromptLocked();
    return;
  }

  const std::string lcp = longestCommonPrefix(candidates);
  if (lcp.size() > prefix.size()) {
    currentInput_.replace(tokenStart, posCopy - tokenStart, lcp);
    cursorPos_ = tokenStart + lcp.size();
    redrawPromptLocked();
    return;
  }

  clearPromptLocked();
  std::string listLine;
  for (std::size_t i = 0; i < candidates.size(); ++i) {
    if (i > 0)
      listLine.append("  ");
    listLine.append(candidates[i]);
  }
  listLine.push_back('\n');
  writeOutputRaw(listLine);
  redrawPromptLocked();
}

void ServerConsole::run() {
#ifdef _WIN32
  HANDLE dupThread = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
                      GetCurrentProcess(), &dupThread, 0, FALSE,
                      DUPLICATE_SAME_ACCESS)) {
    std::lock_guard<std::mutex> lock(winThreadMutex_);
    workerThreadHandle_ = dupThread;
  }
  struct WinThreadHandleGuard {
    std::mutex &mtx;
    void *&slot;
    ~WinThreadHandleGuard() {
      HANDLE h = nullptr;
      {
        std::lock_guard<std::mutex> lock(mtx);
        h = static_cast<HANDLE>(slot);
        slot = nullptr;
      }
      if (h != nullptr)
        (void)CloseHandle(h);
    }
  } threadHandleGuard{winThreadMutex_, workerThreadHandle_};
#endif
  if (ttyMode_)
    runTty();
  else
    runNonTty();
  running_.store(false, std::memory_order_release);
}

void ServerConsole::runNonTty() {
  std::string buffer;
#ifndef _WIN32
  while (!stopping_.load(std::memory_order_acquire)) {
    struct pollfd fds[2]{
        {inputFd_, POLLIN, 0},
        {wakePipe_[0], POLLIN, 0},
    };
    const nfds_t nfds = wakePipe_[0] >= 0 ? 2 : 1;
    const int ready = ::poll(fds, nfds, -1);
    if (ready < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (stopping_.load(std::memory_order_acquire) ||
        (nfds == 2 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))) {
      break;
    }
    if (fds[0].revents & (POLLIN | POLLHUP)) {
      char ch = 0;
      const ssize_t n = ::read(inputFd_, &ch, 1);
      if (n == 0) {
        eofReached_.store(true, std::memory_order_release);
        break;
      }
      if (n < 0) {
        if (errno == EINTR)
          continue;
        break;
      }
      if (ch == '\n' || ch == '\r') {
        pushCompletedLine(std::move(buffer));
        buffer.clear();
      } else {
        buffer.push_back(ch);
      }
      continue;
    }
    if (fds[0].revents & (POLLERR | POLLNVAL))
      break;
  }
  pushCompletedLine(std::move(buffer));
#else
  HANDLE hIn = static_cast<HANDLE>(inputHandle_);
  HANDLE hStop = static_cast<HANDLE>(stopEvent_);
  if (hIn == INVALID_HANDLE_VALUE || hIn == nullptr) {
    eofReached_.store(true, std::memory_order_release);
    return;
  }
  DWORD consoleMode = 0;
  const bool isConsole = (GetConsoleMode(hIn, &consoleMode) != 0);
  if (isConsole) {
    while (!stopping_.load(std::memory_order_acquire)) {
      if (hStop != nullptr) {
        HANDLE waits[2]{hStop, hIn};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 || w == WAIT_FAILED ||
            stopping_.load(std::memory_order_acquire)) {
          break;
        }
        if (w != WAIT_OBJECT_0 + 1)
          continue;
      } else {
        const DWORD w = WaitForSingleObject(hIn, 25);
        if (w == WAIT_TIMEOUT)
          continue;
        if (w != WAIT_OBJECT_0 || stopping_.load(std::memory_order_acquire))
          break;
      }
      DWORD avail = 0;
      if (!GetNumberOfConsoleInputEvents(hIn, &avail) || avail == 0)
        continue;
      INPUT_RECORD rec{};
      DWORD readCount = 0;
      if (!ReadConsoleInputW(hIn, &rec, 1, &readCount) || readCount == 0)
        break;
      if (stopping_.load(std::memory_order_acquire))
        break;
      if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown)
        continue;
      const KEY_EVENT_RECORD &ke = rec.Event.KeyEvent;
      if ((ke.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) !=
              0 &&
          (ke.wVirtualKeyCode == 'C' || ke.uChar.UnicodeChar == 0x03)) {
        if (options_.onShutdownRequest)
          options_.onShutdownRequest();
        continue;
      }
      if (ke.wVirtualKeyCode == VK_RETURN) {
        writeOutputRaw("\n");
        pushCompletedLine(std::move(buffer));
        buffer.clear();
        continue;
      }
      if (ke.wVirtualKeyCode == VK_BACK) {
        if (!buffer.empty()) {
          const std::size_t prev = prevUtf8Boundary(buffer, buffer.size());
          buffer.erase(prev);
          writeOutputRaw("\b \b");
        }
        continue;
      }
      if (ke.uChar.UnicodeChar >= 0x20) {
        const std::string utf8 = utf16CharToUtf8(ke.uChar.UnicodeChar);
        if (!utf8.empty()) {
          buffer.append(utf8);
          writeOutputRaw(utf8);
        }
      }
    }
    pushCompletedLine(std::move(buffer));
    return;
  }

  const DWORD fileType = GetFileType(hIn);
  if (fileType == FILE_TYPE_PIPE) {
    char chunk[256];
    while (!stopping_.load(std::memory_order_acquire)) {
      DWORD avail = 0;
      if (!PeekNamedPipe(hIn, nullptr, 0, nullptr, &avail, nullptr)) {
        eofReached_.store(true, std::memory_order_release);
        break;
      }
      if (avail == 0) {
        if (hStop != nullptr) {
          if (WaitForSingleObject(hStop, 20) == WAIT_OBJECT_0)
            break;
        } else {
          Sleep(20);
        }
        continue;
      }
      const DWORD toRead =
          std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
      DWORD got = 0;
      if (!ReadFile(hIn, chunk, toRead, &got, nullptr) || got == 0) {
        if (GetLastError() != ERROR_OPERATION_ABORTED)
          eofReached_.store(true, std::memory_order_release);
        break;
      }
      for (DWORD i = 0; i < got; ++i) {
        const char ch = chunk[i];
        if (ch == '\n' || ch == '\r') {
          pushCompletedLine(std::move(buffer));
          buffer.clear();
        } else {
          buffer.push_back(ch);
        }
      }
    }
    pushCompletedLine(std::move(buffer));
    return;
  }

  char chunk[256];
  while (!stopping_.load(std::memory_order_acquire)) {
    if (hStop != nullptr && WaitForSingleObject(hStop, 0) == WAIT_OBJECT_0)
      break;
    DWORD got = 0;
    if (!ReadFile(hIn, chunk, sizeof(chunk), &got, nullptr)) {
      if (GetLastError() != ERROR_OPERATION_ABORTED)
        eofReached_.store(true, std::memory_order_release);
      break;
    }
    if (got == 0) {
      eofReached_.store(true, std::memory_order_release);
      break;
    }
    for (DWORD i = 0; i < got; ++i) {
      const char ch = chunk[i];
      if (ch == '\n' || ch == '\r') {
        pushCompletedLine(std::move(buffer));
        buffer.clear();
      } else {
        buffer.push_back(ch);
      }
    }
  }
  pushCompletedLine(std::move(buffer));
#endif
  // Note: stdin EOF in non-TTY mode simply stops reading and NEVER triggers shutdown.
}

void ServerConsole::runTty() {
#ifndef _WIN32
  if (!savedTermios_ || !savedTermios_->active) {
    ttyMode_ = false;
    runNonTty();
    return;
  }

  {
    std::lock_guard<std::mutex> lock(ioMutex_);
    redrawPromptLocked();
  }

  auto readByteWithTimeout = [this](int timeoutMs, unsigned char &out) -> int {
    struct pollfd fds[2]{
        {inputFd_, POLLIN, 0},
        {wakePipe_[0], POLLIN, 0},
    };
    const nfds_t nfds = wakePipe_[0] >= 0 ? 2 : 1;
    const int ready = ::poll(fds, nfds, timeoutMs);
    if (ready <= 0)
      return ready; // 0 = timeout, <0 = error
    if (stopping_.load(std::memory_order_acquire) ||
        (nfds == 2 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))) {
      return -2;
    }
    if (fds[0].revents & (POLLIN | POLLHUP)) {
      const ssize_t n = ::read(inputFd_, &out, 1);
      if (n == 0) {
        eofReached_.store(true, std::memory_order_release);
        return -3;
      }
      if (n < 0)
        return (errno == EINTR) ? 0 : -1;
      return 1;
    }
    return -1;
  };

  while (!stopping_.load(std::memory_order_acquire)) {
    struct pollfd fds[2]{
        {inputFd_, POLLIN, 0},
        {wakePipe_[0], POLLIN, 0},
    };
    const nfds_t nfds = wakePipe_[0] >= 0 ? 2 : 1;
    const int ready = ::poll(fds, nfds, -1);
    if (ready < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (stopping_.load(std::memory_order_acquire) ||
        (nfds == 2 && (fds[1].revents & (POLLIN | POLLERR | POLLHUP)))) {
      break;
    }
    if (fds[0].revents & (POLLERR | POLLNVAL))
      break;
    if ((fds[0].revents & (POLLIN | POLLHUP)) == 0)
      continue;

    unsigned char ch = 0;
    const ssize_t n = ::read(inputFd_, &ch, 1);
    if (n == 0) {
      eofReached_.store(true, std::memory_order_release);
      break;
    }
    if (n < 0) {
      if (errno == EINTR)
        continue;
      break;
    }

    if (ch == 0x03) { // Ctrl+C
      if (options_.onShutdownRequest)
        options_.onShutdownRequest();
      continue;
    }

    if (ch == '\r' || ch == '\n') {
      std::string submitted;
      {
        std::lock_guard<std::mutex> lock(ioMutex_);
        clearPromptLocked();
        writeOutputRaw(options_.prompt);
        writeOutputRaw(currentInput_);
        writeOutputRaw("\n");
        submitted = std::move(currentInput_);
        currentInput_.clear();
        cursorPos_ = 0;
        promptVisible_ = false;
      }
      pushCompletedLine(std::move(submitted));
      if (!stopping_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(ioMutex_);
        redrawPromptLocked();
      }
      continue;
    }

    if (ch == 0x09) { // Tab
      std::lock_guard<std::mutex> lock(ioMutex_);
      handleTabLocked();
      continue;
    }

    if (ch == 0x7F || ch == 0x08) { // Backspace
      std::lock_guard<std::mutex> lock(ioMutex_);
      if (cursorPos_ > 0) {
        const std::size_t prev = prevUtf8Boundary(currentInput_, cursorPos_);
        currentInput_.erase(prev, cursorPos_ - prev);
        cursorPos_ = prev;
        redrawPromptLocked();
      }
      continue;
    }

    if (ch == 0x01) { // Ctrl+A (Home)
      std::lock_guard<std::mutex> lock(ioMutex_);
      cursorPos_ = 0;
      redrawPromptLocked();
      continue;
    }
    if (ch == 0x05) { // Ctrl+E (End)
      std::lock_guard<std::mutex> lock(ioMutex_);
      cursorPos_ = currentInput_.size();
      redrawPromptLocked();
      continue;
    }
    if (ch == 0x0B) { // Ctrl+K (kill to end)
      std::lock_guard<std::mutex> lock(ioMutex_);
      currentInput_.erase(cursorPos_);
      redrawPromptLocked();
      continue;
    }
    if (ch == 0x15) { // Ctrl+U (kill line)
      std::lock_guard<std::mutex> lock(ioMutex_);
      currentInput_.clear();
      cursorPos_ = 0;
      redrawPromptLocked();
      continue;
    }
    if (ch == 0x0C) { // Ctrl+L (clear screen)
      std::lock_guard<std::mutex> lock(ioMutex_);
      writeOutputRaw("\x1b[2J\x1b[H");
      redrawPromptLocked();
      continue;
    }

    if (ch == 0x1B) { // Escape sequence
      unsigned char seq1 = 0;
      if (readByteWithTimeout(50, seq1) != 1)
        continue;
      if (seq1 == '[' || seq1 == 'O') {
        unsigned char seq2 = 0;
        if (readByteWithTimeout(50, seq2) != 1)
          continue;
        std::lock_guard<std::mutex> lock(ioMutex_);
        if (seq2 == 'D') { // Left
          cursorPos_ = prevUtf8Boundary(currentInput_, cursorPos_);
          redrawPromptLocked();
        } else if (seq2 == 'C') { // Right
          cursorPos_ = nextUtf8Boundary(currentInput_, cursorPos_);
          redrawPromptLocked();
        } else if (seq2 == 'H') { // Home
          cursorPos_ = 0;
          redrawPromptLocked();
        } else if (seq2 == 'F') { // End
          cursorPos_ = currentInput_.size();
          redrawPromptLocked();
        } else if (seq2 == 'A') { // Up (history)
          if (!history_.empty() && historyIndex_ > 0) {
            if (historyIndex_ == history_.size())
              draftInput_ = currentInput_;
            --historyIndex_;
            currentInput_ = history_[historyIndex_];
            cursorPos_ = currentInput_.size();
            redrawPromptLocked();
          }
        } else if (seq2 == 'B') { // Down (history)
          if (historyIndex_ < history_.size()) {
            ++historyIndex_;
            if (historyIndex_ == history_.size())
              currentInput_ = draftInput_;
            else
              currentInput_ = history_[historyIndex_];
            cursorPos_ = currentInput_.size();
            redrawPromptLocked();
          }
        } else if (seq2 >= '0' && seq2 <= '9') {
          unsigned char seq3 = 0;
          if (readByteWithTimeout(50, seq3) == 1 && seq3 == '~') {
            if (seq2 == '3') { // Delete
              if (cursorPos_ < currentInput_.size()) {
                const std::size_t nxt =
                    nextUtf8Boundary(currentInput_, cursorPos_);
                currentInput_.erase(cursorPos_, nxt - cursorPos_);
                redrawPromptLocked();
              }
            } else if (seq2 == '1' || seq2 == '7') { // Home
              cursorPos_ = 0;
              redrawPromptLocked();
            } else if (seq2 == '4' || seq2 == '8') { // End
              cursorPos_ = currentInput_.size();
              redrawPromptLocked();
            }
          }
        }
      }
      continue;
    }

    // Printable ASCII or UTF-8 lead/continuation byte.
    if (ch >= 0x20) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      currentInput_.insert(cursorPos_, 1, static_cast<char>(ch));
      ++cursorPos_;
      redrawPromptLocked();
    }
  }

  {
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (promptVisible_) {
      clearPromptLocked();
      promptVisible_ = false;
    }
  }
  if (savedTermios_ && savedTermios_->active) {
    (void)::tcsetattr(savedTermios_->fd, TCSANOW, &savedTermios_->orig);
    savedTermios_->active = false;
  }
#else
  HANDLE hIn = static_cast<HANDLE>(inputHandle_);
  HANDLE hOut = static_cast<HANDLE>(outputHandle_);
  HANDLE hStop = static_cast<HANDLE>(stopEvent_);
  if (hIn == INVALID_HANDLE_VALUE || hIn == nullptr) {
    ttyMode_ = false;
    runNonTty();
    return;
  }
  DWORD origOutMode = 0;
  if (hOut != INVALID_HANDLE_VALUE && hOut != nullptr &&
      GetConsoleMode(hOut, &origOutMode)) {
    (void)SetConsoleMode(hOut, origOutMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
  }
  DWORD origInMode = 0;
  if (!GetConsoleMode(hIn, &origInMode)) {
    ttyMode_ = false;
    runNonTty();
    return;
  }
  (void)SetConsoleMode(hIn, ENABLE_WINDOW_INPUT);

  {
    std::lock_guard<std::mutex> lock(ioMutex_);
    redrawPromptLocked();
  }

  while (!stopping_.load(std::memory_order_acquire)) {
    if (hStop != nullptr) {
      HANDLE waits[2]{hStop, hIn};
      const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
      if (w == WAIT_OBJECT_0 || w == WAIT_FAILED ||
          stopping_.load(std::memory_order_acquire)) {
        break;
      }
      if (w != WAIT_OBJECT_0 + 1)
        continue;
    } else {
      const DWORD w = WaitForSingleObject(hIn, 25);
      if (w == WAIT_TIMEOUT)
        continue;
      if (w != WAIT_OBJECT_0 || stopping_.load(std::memory_order_acquire))
        break;
    }
    DWORD avail = 0;
    if (!GetNumberOfConsoleInputEvents(hIn, &avail) || avail == 0)
      continue;
    INPUT_RECORD rec{};
    DWORD readCount = 0;
    if (!ReadConsoleInputW(hIn, &rec, 1, &readCount) || readCount == 0)
      break;
    if (stopping_.load(std::memory_order_acquire))
      break;
    if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown)
      continue;
    const KEY_EVENT_RECORD &ke = rec.Event.KeyEvent;
    if ((ke.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0 &&
        (ke.wVirtualKeyCode == 'C' || ke.uChar.UnicodeChar == 0x03)) {
      if (options_.onShutdownRequest)
        options_.onShutdownRequest();
      continue;
    }
    if (ke.wVirtualKeyCode == VK_RETURN) {
      std::string submitted;
      {
        std::lock_guard<std::mutex> lock(ioMutex_);
        clearPromptLocked();
        writeOutputRaw(options_.prompt);
        writeOutputRaw(currentInput_);
        writeOutputRaw("\n");
        submitted = std::move(currentInput_);
        currentInput_.clear();
        cursorPos_ = 0;
        promptVisible_ = false;
      }
      pushCompletedLine(std::move(submitted));
      if (!stopping_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(ioMutex_);
        redrawPromptLocked();
      }
      continue;
    }
    if (ke.wVirtualKeyCode == VK_TAB) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      handleTabLocked();
      continue;
    }
    if (ke.wVirtualKeyCode == VK_BACK) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      if (cursorPos_ > 0) {
        const std::size_t prev = prevUtf8Boundary(currentInput_, cursorPos_);
        currentInput_.erase(prev, cursorPos_ - prev);
        cursorPos_ = prev;
        redrawPromptLocked();
      }
      continue;
    }
    if (ke.wVirtualKeyCode == VK_DELETE) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      if (cursorPos_ < currentInput_.size()) {
        const std::size_t nxt = nextUtf8Boundary(currentInput_, cursorPos_);
        currentInput_.erase(cursorPos_, nxt - cursorPos_);
        redrawPromptLocked();
      }
      continue;
    }
    if (ke.wVirtualKeyCode == VK_LEFT) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      cursorPos_ = prevUtf8Boundary(currentInput_, cursorPos_);
      redrawPromptLocked();
      continue;
    }
    if (ke.wVirtualKeyCode == VK_RIGHT) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      cursorPos_ = nextUtf8Boundary(currentInput_, cursorPos_);
      redrawPromptLocked();
      continue;
    }
    if (ke.wVirtualKeyCode == VK_HOME) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      cursorPos_ = 0;
      redrawPromptLocked();
      continue;
    }
    if (ke.wVirtualKeyCode == VK_END) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      cursorPos_ = currentInput_.size();
      redrawPromptLocked();
      continue;
    }
    if (ke.wVirtualKeyCode == VK_UP) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      if (!history_.empty() && historyIndex_ > 0) {
        if (historyIndex_ == history_.size())
          draftInput_ = currentInput_;
        --historyIndex_;
        currentInput_ = history_[historyIndex_];
        cursorPos_ = currentInput_.size();
        redrawPromptLocked();
      }
      continue;
    }
    if (ke.wVirtualKeyCode == VK_DOWN) {
      std::lock_guard<std::mutex> lock(ioMutex_);
      if (historyIndex_ < history_.size()) {
        ++historyIndex_;
        currentInput_ = (historyIndex_ == history_.size())
                            ? draftInput_
                            : history_[historyIndex_];
        cursorPos_ = currentInput_.size();
        redrawPromptLocked();
      }
      continue;
    }
    if (ke.uChar.UnicodeChar >= 0x20) {
      const std::string utf8 = utf16CharToUtf8(ke.uChar.UnicodeChar);
      if (!utf8.empty()) {
        std::lock_guard<std::mutex> lock(ioMutex_);
        currentInput_.insert(cursorPos_, utf8);
        cursorPos_ += utf8.size();
        redrawPromptLocked();
      }
    }
  }

  {
    std::lock_guard<std::mutex> lock(ioMutex_);
    if (promptVisible_) {
      clearPromptLocked();
      promptVisible_ = false;
    }
  }
  (void)SetConsoleMode(hIn, origInMode);
#endif
}

} // namespace tuff::server
