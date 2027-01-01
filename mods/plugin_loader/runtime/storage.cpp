#include "storage.hpp"

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <utility>
#include <unistd.h>

namespace tuff::plugin {
namespace {
using View = std::string_view;
using Fields = std::map<std::string, std::string>;
constexpr size_t maxValue = 65536, maxFile = 1024 * 1024, maxKeys = 4096;
constexpr char configName[] = "config.toml", primary[] = "data.db", backup[] = "data.db.bak";

bool validKey(View s) {
  return !s.empty() && s.size() <= 128 && s.front() != '.' && s.back() != '.' &&
         s.find("..") == View::npos &&
         s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == View::npos;
}

std::string copy(TpString input) {
  return input.size ? std::string(input.data, input.size) : std::string{};
}

TpStatus output(View value, char *buffer, uint32_t *capacity) {
  const auto available = *capacity;
  *capacity = static_cast<uint32_t>(value.size());
  if (!buffer || available < value.size()) return TP_SHORT;
  if (!value.empty()) std::memcpy(buffer, value.data(), value.size());
  return TP_OK;
}

[[noreturn]] void failure(const char *name) {
  throw std::system_error(errno, std::generic_category(), name);
}

struct File {
  int fd;
  explicit File(int handle) : fd(handle) {}
  File(const File &) = delete;
  File &operator=(const File &) = delete;
  ~File() { if (fd >= 0) ::close(fd); }
};

// Never resolve a plugin-provided path. Pin both directory components, and
// reject links even if an administrator changes the tree between operations.
File directory(const std::filesystem::path &server, const std::string &id, bool create) {
  constexpr int flags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
  File root(::open(server.c_str(), flags));
  if (root.fd < 0) failure("server directory");
  auto child = [&](int dir, const char *name) {
    if (create && ::mkdirat(dir, name, 0700) && errno != EEXIST) failure(name);
    int fd = ::openat(dir, name, flags);
    if (fd < 0 && (create || errno != ENOENT)) failure(name);
    return fd;
  };
  File parent(child(root.fd, "plugin-data"));
  return File(parent.fd < 0 ? -1 : child(parent.fd, id.c_str()));
}

std::optional<std::string> readFile(int dir, const char *name) {
  if (dir < 0) return {};
  File file(::openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (file.fd < 0) {
    if (errno == ENOENT) return {};
    failure(name);
  }
  struct stat st{};
  if (::fstat(file.fd, &st)) failure(name);
  if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size < 0 ||
      static_cast<uintmax_t>(st.st_size) > maxFile)
    throw std::runtime_error(std::string(name) + ": unsafe or oversized file");
  std::string bytes(static_cast<size_t>(st.st_size) + 1, '\0');
  size_t offset = 0;
  while (offset < bytes.size()) {
    const auto n = ::read(file.fd, bytes.data() + offset, bytes.size() - offset);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) failure(name);
    if (!n) break;
    offset += static_cast<size_t>(n);
  }
  if (offset + 1 != bytes.size()) throw std::runtime_error(std::string(name) + ": file changed");
  bytes.resize(offset);
  return bytes;
}

void replace(int dir, const char *name, View bytes) {
  if (bytes.size() > maxFile) throw std::runtime_error("plugin file size limit");
  const auto temp = std::string(name) + ".tmp." + std::to_string(::getpid());
  File file(::openat(dir, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
  if (file.fd < 0) failure(name);
  try {
    while (!bytes.empty()) {
      auto n = ::write(file.fd, bytes.data(), bytes.size());
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) failure(name);
      bytes.remove_prefix(static_cast<size_t>(n));
    }
    if (::fsync(file.fd)) failure(name);
    if (::renameat(dir, temp.c_str(), dir, name)) failure(name);
    // A successful rename already changed the visible state. Reporting failure
    // now would leave the caller's in-memory protection list behind the file.
    if (::fsync(dir))
      std::fprintf(stderr, "[plugin] %s: directory sync failed (%d)\n", name, errno);
  } catch (...) {
    ::unlinkat(dir, temp.c_str(), 0);
    throw;
  }
}

constexpr View magic = "TUFF-DATA 1\n";

std::string encode(const Fields &fields) {
  std::string result(magic);
  for (const auto &[key, value] : fields)
    result += key + " " + std::to_string(value.size()) + "\n" + value + "\n";
  return result + "END\n";
}

struct Corrupt : std::runtime_error {
  Corrupt() : std::runtime_error("truncated or malformed plugin data") {}
};

Fields decode(View bytes) {
  if (!bytes.starts_with(magic)) {
    if (magic.starts_with(bytes)) throw Corrupt();
    throw std::runtime_error("unknown plugin data format/version");
  }
  bytes.remove_prefix(magic.size());
  Fields fields;
  while (bytes != "END\n") {
    const auto space = bytes.find(' ');
    if (space == View::npos || !validKey(bytes.substr(0, space)) || fields.size() >= maxKeys)
      throw Corrupt();
    std::string key(bytes.substr(0, space));
    bytes.remove_prefix(space + 1);
    size_t length{};
    const auto end = bytes.data() + bytes.size();
    auto [p, ec] = std::from_chars(bytes.data(), end, length);
    if (ec != std::errc{} || p == end || *p != '\n' || length > maxValue) throw Corrupt();
    bytes.remove_prefix(static_cast<size_t>(p - bytes.data()) + 1);
    if (length >= bytes.size() || bytes[length] != '\n' ||
        !fields.emplace(key, bytes.substr(0, length)).second) throw Corrupt();
    bytes.remove_prefix(length + 1);
  }
  return fields;
}

Fields load(int dir, bool &recovered) {
  const auto bytes = readFile(dir, primary);
  if (bytes) {
    try {
      return decode(*bytes);
    } catch (const Corrupt &) {
      // Never reinterpret an unsupported version as damage.
    }
  }
  if (auto saved = readFile(dir, backup)) {
    auto fields = decode(*saved);
    recovered = true;
    return fields;
  }
  if (bytes) throw Corrupt();
  return {};
}

View trim(View s) {
  const auto i = s.find_first_not_of(" \t\r");
  return i == View::npos ? View{} : s.substr(i, s.find_last_not_of(" \t\r") - i + 1);
}

enum class Kind { Boolean, Integer, Text };

Kind kind(View s) {
  if (s == "true" || s == "false") return Kind::Boolean;
  if (!s.empty()) {
    int64_t n{};
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec == std::errc{} && p == s.data() + s.size()) return Kind::Integer;
  }
  return Kind::Text;
}

// Flat TOML subset: bare names, booleans, decimal integers and literal strings.
Fields parse(View text, const Fields &defaults, const Fields *known = nullptr) {
  Fields result;
  unsigned line = 0;
  while (!text.empty()) {
    ++line;
    auto end = text.find('\n');
    auto row = trim(text.substr(0, end));
    text.remove_prefix(end == View::npos ? text.size() : end + 1);
    if (row.empty() || row.front() == '#') continue;
    const auto eq = row.find('=');
    const std::string key(trim(row.substr(0, eq)));
    auto error = [&](const char *reason) {
      throw std::runtime_error("config.toml:" + std::to_string(line) + " " + key + ": " + reason);
    };
    if (eq == View::npos || !validKey(key)) error("expected field = value");
    auto value = trim(row.substr(eq + 1));
    Kind type = Kind::Text;
    if (value.starts_with('\'') || value.starts_with('"')) {
      const auto close = value.find(value.front(), 1);
      if (close == View::npos) error("unterminated string");
      auto tail = trim(value.substr(close + 1));
      if (!tail.empty() && !tail.starts_with('#')) error("trailing characters");
      if (value.front() == '"' && value.find('\\') < close) error("escapes not supported");
      value = value.substr(1, close - 1);
    } else {
      value = trim(value.substr(0, value.find('#')));
      type = kind(value);
      if (type == Kind::Text) error("expected boolean, integer or quoted text");
    }
    if (value.size() > maxValue || value.find_first_of("\r\0", 0, 2) != View::npos)
      error("invalid value");
    if (key == "schema" && (type != Kind::Integer || value != "1")) error("expected schema 1");
    auto field = defaults.find(key);
    if (field != defaults.end() && kind(field->second) != type) error("wrong type");
    if (known && !known->contains(key) && field == defaults.end()) error("unknown field");
    if (result.size() >= maxKeys || !result.emplace(key, value).second) error("duplicate or too many fields");
  }
  if (!result.contains("schema")) throw std::runtime_error("config.toml: missing schema");
  return result;
}
} // namespace

Storage::Storage(const std::filesystem::path &serverDir, const std::string &pluginId, bool candidate)
    : server_(std::filesystem::absolute(serverDir)), id_(pluginId), candidate_(candidate) {
  if (!validKey(id_) || id_.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
    throw std::invalid_argument("invalid plugin id");
  auto dir = directory(server_, id_, !candidate_);
  bool recovered = false;
  data_ = load(dir.fd, recovered);
  if (recovered) {
    std::fprintf(stderr, "[plugin] %s: recovering data from data.db.bak\n", id_.c_str());
    if (!candidate_) replace(dir.fd, primary, encode(data_));
  }
  reload();
}

void Storage::reload() {
  auto dir = directory(server_, id_, !candidate_);
  auto bytes = readFile(dir.fd, configName);
  if (!bytes && configOnDisk_) throw std::runtime_error("config.toml: missing file");
  std::string text = bytes ? std::move(*bytes) : "schema = 1\n";
  auto settings = parse(text, defaults_, defaults_.empty() ? nullptr : &settings_);
  if (!bytes && !candidate_) replace(dir.fd, configName, text);
  configOnDisk_ = bytes.has_value() || !candidate_;
  settings_.swap(settings);
  configText_.swap(text);
}

TpStatus Storage::config(TpString key, TpString fallback, char *buffer, uint32_t *capacity) {
  if (!capacity || !key.data || key.size > 128 || fallback.size > maxValue ||
      (!fallback.data && fallback.size)) return TP_INVALID;
  const auto name = copy(key), value = copy(fallback);
  if (!validKey(name) || name == "schema" || value.find_first_of("'\r\n\0", 0, 4) != std::string::npos)
    return TP_INVALID;
  if (auto it = defaults_.find(name); it != defaults_.end()) {
    if (it->second != value) return TP_INVALID;
  } else {
    if (defaults_.size() >= maxKeys - 1) return TP_INVALID;
    Fields schema = defaults_;
    schema.emplace(name, value);
    if (!settings_.contains(name) && !candidate_) {
      auto dir = directory(server_, id_, true);
      auto previous = readFile(dir.fd, configName);
      if (previous.has_value() != configOnDisk_ || (previous && *previous != configText_))
        throw std::runtime_error("config.toml: reload required");
      auto literal = kind(value) == Kind::Text ? "'" + value + "'" : value;
      auto text = configText_ + (configText_.ends_with('\n') ? "" : "\n") + name + " = " + literal + "\n";
      auto settings = parse(text, schema);
      replace(dir.fd, configName, text);
      configOnDisk_ = true;
      settings_.swap(settings);
      configText_.swap(text);
    } else {
      // The host maps exceptions to ABI status codes. Retain the line and
      // field for a type error discovered during the first declaration.
      try {
        parse(configText_, schema);
      } catch (const std::runtime_error &e) {
        std::fprintf(stderr, "[plugin] %s: %s\n", id_.c_str(), e.what());
        throw;
      }
    }
    defaults_.swap(schema);
  }
  const auto it = settings_.find(name);
  return output(it == settings_.end() ? value : it->second, buffer, capacity);
}

TpStatus Storage::get(TpString key, char *buffer, uint32_t *capacity) {
  if (!capacity || !key.data || key.size > 128) return TP_INVALID;
  const auto name = copy(key);
  if (!validKey(name)) return TP_INVALID;
  const auto it = data_.find(name);
  if (it == data_.end()) return TP_NOT_LOADED;
  return output(it->second, buffer, capacity);
}

TpStatus Storage::put(TpString key, TpString value) {
  if (candidate_) return TP_DENIED;
  if (!key.data || key.size > 128 || value.size > maxValue || (!value.data && value.size)) return TP_INVALID;
  const auto name = copy(key);
  if (!validKey(name) || (data_.size() >= maxKeys && !data_.contains(name))) return TP_INVALID;
  auto dir = directory(server_, id_, true);
  bool recovered = false;
  if (load(dir.fd, recovered) != data_) return TP_CONFLICT;
  auto next = data_;
  next[name] = copy(value);
  auto bytes = encode(next);
  if (bytes.size() > maxFile) return TP_INVALID;
  if (!recovered && !data_.empty()) {
    (void)readFile(dir.fd, backup); // Reject links and non-files before replacing the backup.
    replace(dir.fd, backup, encode(data_));
  }
  replace(dir.fd, primary, bytes);
  data_.swap(next);
  return TP_OK;
}
} // namespace tuff::plugin
