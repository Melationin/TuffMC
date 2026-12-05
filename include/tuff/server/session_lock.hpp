#pragma once
/// @file session_lock.hpp
/// @brief Cross-platform world directory lock (`session.lock`), mutually exclusive
/// with Minecraft Java Edition 26.1 `DirectoryLock`.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace tuff::server {

/// Exclusive RAII lock on `<worldDir>/session.lock`.
///
/// POSIX uses `open(O_CREAT | O_RDWR)` + `fcntl(F_SETLK, F_WRLCK)` (compatible
/// with Java `FileChannel.tryLock()`) guarded by an in-process inode registry so
/// same-process re-acquisition or probing never inadvertently drops an active
/// POSIX `fcntl` lock on `close()`.
///
/// Windows uses `CreateFileW(FILE_SHARE_READ | FILE_SHARE_WRITE)` +
/// `LockFileEx(LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0)`.
class SessionLock {
public:
  /// UTF-8 snowman (`U+2603`) written to `session.lock`, matching vanilla `DirectoryLock`.
  static constexpr std::string_view kLockMarker = "\xE2\x98\x83";

  SessionLock() noexcept = default;
  ~SessionLock();

  SessionLock(SessionLock &&other) noexcept;
  SessionLock &operator=(SessionLock &&other) noexcept;
  SessionLock(const SessionLock &) = delete;
  SessionLock &operator=(const SessionLock &) = delete;

  /// Acquire an exclusive lock on `<worldDir>/session.lock`.
  /// Creates `worldDir` if needed. On failure returns `std::nullopt` and
  /// populates `outError` if non-null.
  static std::optional<SessionLock> acquire(const std::filesystem::path &worldDir,
                                            std::string *outError = nullptr);

  /// Read-only probe returning `true` if `<worldDir>/session.lock` is currently
  /// locked by another process or an active `SessionLock`. Never creates or
  /// modifies `session.lock`.
  static bool isLockedByOther(const std::filesystem::path &worldDir,
                              std::string *outError = nullptr);

  /// Release the lock immediately (safe to call multiple times).
  void release() noexcept;

  bool isLocked() const noexcept;
  explicit operator bool() const noexcept { return isLocked(); }

  const std::filesystem::path &path() const noexcept { return lockPath_; }

private:
  std::filesystem::path lockPath_;
#ifdef _WIN32
  void *handle_ = nullptr;
#else
  int fd_ = -1;
  std::uint64_t dev_ = 0;
  std::uint64_t ino_ = 0;
  bool hasInode_ = false;
#endif
};

} // namespace tuff::server
