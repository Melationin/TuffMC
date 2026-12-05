#include "tuff/server/session_lock.hpp"

#include <cstring>
#include <mutex>
#include <unordered_set>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tuff::server {

namespace {

#ifndef _WIN32
struct InodeKey {
  std::uint64_t dev = 0;
  std::uint64_t ino = 0;
  bool operator==(const InodeKey &other) const noexcept {
    return dev == other.dev && ino == other.ino;
  }
};

struct InodeKeyHash {
  std::size_t operator()(const InodeKey &k) const noexcept {
    const std::size_t h1 = std::hash<std::uint64_t>{}(k.dev);
    const std::size_t h2 = std::hash<std::uint64_t>{}(k.ino);
    return h1 ^ (h2 * 11400714819323198485ULL + 0x9e3779b97f4a7c15ULL +
                 (h1 << 6) + (h1 >> 2));
  }
};

std::mutex &inProcessLockMutex() {
  static std::mutex m;
  return m;
}

std::unordered_set<InodeKey, InodeKeyHash> &inProcessActiveInodes() {
  static std::unordered_set<InodeKey, InodeKeyHash> active;
  return active;
}

bool writeAllFd(int fd, const char *data, std::size_t size) noexcept {
  std::size_t offset = 0;
  while (offset < size) {
    const ssize_t n = ::write(fd, data + offset, size - offset);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    offset += static_cast<std::size_t>(n);
  }
  return true;
}
#else
std::string formatWin32Error(DWORD err) {
  LPSTR buf = nullptr;
  const DWORD len = FormatMessageA(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPSTR>(&buf), 0, nullptr);
  std::string msg;
  if (len > 0 && buf != nullptr) {
    msg.assign(buf, len);
    while (!msg.empty() && (msg.back() == '\r' || msg.back() == '\n'))
      msg.pop_back();
    LocalFree(buf);
  } else {
    msg = "Win32 error " + std::to_string(err);
  }
  return msg;
}
#endif

} // namespace

SessionLock::~SessionLock() { release(); }

SessionLock::SessionLock(SessionLock &&other) noexcept
    : lockPath_(std::move(other.lockPath_))
#ifdef _WIN32
      ,
      handle_(std::exchange(other.handle_, nullptr))
#else
      ,
      fd_(std::exchange(other.fd_, -1)),
      dev_(std::exchange(other.dev_, 0)),
      ino_(std::exchange(other.ino_, 0)),
      hasInode_(std::exchange(other.hasInode_, false))
#endif
{
}

SessionLock &SessionLock::operator=(SessionLock &&other) noexcept {
  if (this == &other)
    return *this;
  release();
  lockPath_ = std::move(other.lockPath_);
#ifdef _WIN32
  handle_ = std::exchange(other.handle_, nullptr);
#else
  fd_ = std::exchange(other.fd_, -1);
  dev_ = std::exchange(other.dev_, 0);
  ino_ = std::exchange(other.ino_, 0);
  hasInode_ = std::exchange(other.hasInode_, false);
#endif
  return *this;
}

bool SessionLock::isLocked() const noexcept {
#ifdef _WIN32
  return handle_ != nullptr;
#else
  return fd_ >= 0;
#endif
}

void SessionLock::release() noexcept {
#ifdef _WIN32
  if (handle_ != nullptr) {
    OVERLAPPED ov{};
    (void)UnlockFileEx(static_cast<HANDLE>(handle_), 0, 1, 0, &ov);
    (void)CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
  }
#else
  if (!hasInode_ && fd_ < 0) {
    lockPath_.clear();
    return;
  }
  std::lock_guard<std::mutex> guard(inProcessLockMutex());
  if (hasInode_) {
    inProcessActiveInodes().erase(InodeKey{dev_, ino_});
    hasInode_ = false;
    dev_ = 0;
    ino_ = 0;
  }
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
#endif
  lockPath_.clear();
}

std::optional<SessionLock>
SessionLock::acquire(const std::filesystem::path &worldDir,
                     std::string *outError) {
  if (worldDir.empty()) {
    if (outError)
      *outError = "world directory is empty";
    return std::nullopt;
  }

  std::error_code ec;
  std::filesystem::create_directories(worldDir, ec);
  if (ec) {
    if (outError) {
      *outError = "cannot create world directory '" + worldDir.string() +
                  "': " + ec.message();
    }
    return std::nullopt;
  }

  const std::filesystem::path lockPath = worldDir / "session.lock";

#ifdef _WIN32
  const std::wstring wpath = lockPath.wstring();
  HANDLE h = CreateFileW(
      wpath.c_str(), GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
      FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD err = GetLastError();
    if (outError) {
      *outError = "cannot open session.lock '" + lockPath.string() +
                  "': " + formatWin32Error(err);
    }
    return std::nullopt;
  }

  OVERLAPPED ov{};
  if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1,
                  0, &ov)) {
    const DWORD err = GetLastError();
    CloseHandle(h);
    if (outError) {
      *outError = "world is already locked '" + lockPath.string() +
                  "': " + formatWin32Error(err);
    }
    return std::nullopt;
  }

  LARGE_INTEGER zero{};
  if (!SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) {
    const DWORD err = GetLastError();
    OVERLAPPED uov{};
    UnlockFileEx(h, 0, 1, 0, &uov);
    CloseHandle(h);
    if (outError)
      *outError = "failed to seek session.lock: " + formatWin32Error(err);
    return std::nullopt;
  }

  DWORD written = 0;
  if (!WriteFile(h, kLockMarker.data(), static_cast<DWORD>(kLockMarker.size()),
                 &written, nullptr) ||
      written != kLockMarker.size() || !SetEndOfFile(h)) {
    const DWORD err = GetLastError();
    OVERLAPPED uov{};
    UnlockFileEx(h, 0, 1, 0, &uov);
    CloseHandle(h);
    if (outError)
      *outError = "failed to write session.lock: " + formatWin32Error(err);
    return std::nullopt;
  }

  SessionLock result;
  result.lockPath_ = lockPath;
  result.handle_ = h;
  return result;
#else
  std::optional<SessionLock> result;
  {
    std::lock_guard<std::mutex> guard(inProcessLockMutex());

    // Check in-process active locks BEFORE calling open/close so we never
    // inadvertently drop an existing fcntl lock owned by this process.
    struct stat preSt {};
    if (::stat(lockPath.c_str(), &preSt) == 0) {
      const InodeKey preKey{static_cast<std::uint64_t>(preSt.st_dev),
                            static_cast<std::uint64_t>(preSt.st_ino)};
      if (inProcessActiveInodes().contains(preKey)) {
        if (outError)
          *outError = "world is already locked: " + lockPath.string();
        return std::nullopt;
      }
    }

    const int fd = ::open(lockPath.c_str(), O_CREAT | O_RDWR, 0666);
    if (fd < 0) {
      if (outError) {
        *outError = "cannot open session.lock '" + lockPath.string() +
                    "': " + std::strerror(errno);
      }
      return std::nullopt;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      const int err = errno;
      ::close(fd);
      if (outError) {
        *outError = "cannot stat session.lock '" + lockPath.string() +
                    "': " + std::strerror(err);
      }
      return std::nullopt;
    }

    const InodeKey key{static_cast<std::uint64_t>(st.st_dev),
                       static_cast<std::uint64_t>(st.st_ino)};
    if (inProcessActiveInodes().contains(key)) {
      ::close(fd);
      if (outError)
        *outError = "world is already locked: " + lockPath.string();
      return std::nullopt;
    }

    struct flock fl {};
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    if (::fcntl(fd, F_SETLK, &fl) != 0) {
      const int err = errno;
      ::close(fd);
      if (outError) {
        *outError = "world is already locked '" + lockPath.string() +
                    "': " + std::strerror(err);
      }
      return std::nullopt;
    }

    // Only mutate contents after holding the exclusive lock.
    if (::lseek(fd, 0, SEEK_SET) < 0 ||
        !writeAllFd(fd, kLockMarker.data(), kLockMarker.size()) ||
        ::ftruncate(fd, static_cast<off_t>(kLockMarker.size())) != 0) {
      const int err = errno;
      ::close(fd);
      if (outError) {
        *outError = "failed to write session.lock '" + lockPath.string() +
                    "': " + std::strerror(err);
      }
      return std::nullopt;
    }

    inProcessActiveInodes().insert(key);

    result.emplace();
    result->lockPath_ = lockPath;
    result->fd_ = fd;
    result->dev_ = key.dev;
    result->ino_ = key.ino;
    result->hasInode_ = true;
  }
  return result;
#endif
}

bool SessionLock::isLockedByOther(const std::filesystem::path &worldDir,
                                  std::string *outError) {
  if (worldDir.empty())
    return false;
  const std::filesystem::path lockPath = worldDir / "session.lock";

#ifdef _WIN32
  const std::wstring wpath = lockPath.wstring();
  if (GetFileAttributesW(wpath.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  HANDLE h = CreateFileW(
      wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
      return false;
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION)
      return true;
    if (outError)
      *outError = "cannot probe session.lock: " + formatWin32Error(err);
    return false;
  }
  OVERLAPPED ov{};
  // Shared lock probe (no LOCKFILE_EXCLUSIVE_LOCK): fails immediately if an
  // exclusive lock is held by any process or handle.
  if (!LockFileEx(h, LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) {
    const DWORD err = GetLastError();
    CloseHandle(h);
    if (err == ERROR_LOCK_VIOLATION)
      return true;
    if (outError)
      *outError = "failed to probe session.lock: " + formatWin32Error(err);
    return false;
  }
  OVERLAPPED uov{};
  (void)UnlockFileEx(h, 0, 1, 0, &uov);
  CloseHandle(h);
  return false;
#else
  std::lock_guard<std::mutex> guard(inProcessLockMutex());

  struct stat st {};
  if (::stat(lockPath.c_str(), &st) != 0) {
    if (errno == ENOENT)
      return false;
    if (outError)
      *outError = "cannot stat session.lock: " + std::string(std::strerror(errno));
    return false;
  }

  const InodeKey key{static_cast<std::uint64_t>(st.st_dev),
                     static_cast<std::uint64_t>(st.st_ino)};
  if (inProcessActiveInodes().contains(key))
    return true;

  const int fd = ::open(lockPath.c_str(), O_RDONLY);
  if (fd < 0) {
    if (errno == ENOENT)
      return false;
    if (outError)
      *outError = "cannot open session.lock: " + std::string(std::strerror(errno));
    return false;
  }

  struct flock fl {};
  fl.l_type = F_WRLCK;
  fl.l_whence = SEEK_SET;
  fl.l_start = 0;
  fl.l_len = 0;
  if (::fcntl(fd, F_GETLK, &fl) != 0) {
    const int err = errno;
    ::close(fd);
    if (outError)
      *outError = "fcntl(F_GETLK) failed: " + std::string(std::strerror(err));
    return false;
  }
  ::close(fd);
  return fl.l_type != F_UNLCK;
#endif
}

} // namespace tuff::server
