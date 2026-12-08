#include "tuff/network/player_list_store.hpp"

#include "tuff/core/json.hpp"
#include "tuff/network/session.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace tuff::net {
namespace {

bool equalsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

std::string toLowerAscii(std::string_view sv) {
  std::string out(sv);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool isHexDigit(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

bool isExpired(const std::optional<std::chrono::system_clock::time_point> &exp,
               std::chrono::system_clock::time_point now) noexcept {
  return exp.has_value() && *exp < now;
}

JsonDoc readJsonArrayFile(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("cannot open json list: " + path.string());
  std::ostringstream buf;
  buf << in.rdbuf();
  const std::string text = buf.str();
  if (text.empty())
    return {};
  std::string err;
  JsonDoc doc = JsonDoc::parse(text, &err);
  if (!doc) {
    throw std::runtime_error("invalid json in " + path.string() + ": " + err);
  }
  if (doc.root().isNull())
    return {};
  if (!doc.root().isArray()) {
    throw std::runtime_error("expected JSON array in " + path.string());
  }
  return doc;
}

void writeJsonArrayAtomic(const std::filesystem::path &path,
                          const JsonMutDoc &doc) {
  if (path.empty())
    return;
  const auto parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      throw std::runtime_error("cannot create directory for " + path.string() +
                               ": " + ec.message());
    }
  }
  const std::string json = doc.serialize(true) + "\n";
  const auto tmp = path.parent_path() / (path.filename().string() + ".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
      throw std::runtime_error("cannot write json list: " + path.string());
    out.write(json.data(), static_cast<std::streamsize>(json.size()));
    out.flush();
    if (!out)
      throw std::runtime_error("cannot flush json list: " + path.string());
  }
  std::error_code ec;
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    throw std::runtime_error("cannot replace json list: " + path.string());
  }
}

std::optional<std::string> jsonStringField(JsonVal obj, std::string_view key) {
  JsonVal v = obj[key];
  if (!v.isString())
    return std::nullopt;
  return v.asString();
}

std::optional<int> jsonIntField(JsonVal obj, std::string_view key) {
  JsonVal v = obj[key];
  if (!v.isNumber())
    return std::nullopt;
  return v.asInt();
}

std::optional<bool> jsonBoolField(JsonVal obj, std::string_view key) {
  JsonVal v = obj[key];
  if (!v.isBool())
    return std::nullopt;
  return v.asBool();
}

std::int64_t timegmPortable(std::tm *tmUtc) noexcept {
#ifdef _WIN32
  return static_cast<std::int64_t>(_mkgmtime(tmUtc));
#else
  return static_cast<std::int64_t>(::timegm(tmUtc));
#endif
}

} // namespace

PlayerListStore::PlayerListStore(std::filesystem::path directory)
    : directory_(std::move(directory)) {}

void PlayerListStore::setDefaultOpLevel(int level) noexcept {
  defaultOpLevel_ = std::clamp(level, 0, 4);
}

std::string
PlayerListStore::formatUuid(std::span<const std::uint8_t, 16> bytes) {
  char buf[37]{};
  std::snprintf(
      buf, sizeof(buf),
      "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
      bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6],
      bytes[7], bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13],
      bytes[14], bytes[15]);
  return std::string(buf);
}

std::optional<std::string> PlayerListStore::normalizeUuid(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
    text.remove_prefix(1);
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
    text.remove_suffix(1);
  if (text.size() == 36) {
    for (std::size_t i = 0; i < 36; ++i) {
      if (i == 8 || i == 13 || i == 18 || i == 23) {
        if (text[i] != '-')
          return std::nullopt;
      } else if (!isHexDigit(text[i])) {
        return std::nullopt;
      }
    }
    return toLowerAscii(text);
  }
  if (text.size() == 32) {
    for (char c : text) {
      if (!isHexDigit(c))
        return std::nullopt;
    }
    const std::string lower = toLowerAscii(text);
    return lower.substr(0, 8) + "-" + lower.substr(8, 4) + "-" +
           lower.substr(12, 4) + "-" + lower.substr(16, 4) + "-" +
           lower.substr(20, 12);
  }
  return std::nullopt;
}

std::string PlayerListStore::normalizeIpAddress(std::string_view rawAddress) {
  std::string ip(rawAddress);
  const auto slash = ip.find('/');
  if (slash != std::string::npos)
    ip = ip.substr(slash + 1);
  if (!ip.empty() && ip.front() == '[') {
    const auto closeBracket = ip.find(']');
    if (closeBracket != std::string::npos)
      return ip.substr(1, closeBracket - 1);
  }
  const auto firstColon = ip.find(':');
  const auto lastColon = ip.rfind(':');
  if (firstColon != std::string::npos && firstColon == lastColon) {
    ip = ip.substr(0, firstColon);
  }
  return ip;
}

std::string PlayerListStore::offlineUuidString(std::string_view name) {
  const Uuid u = offlineUuid(name);
  return formatUuid(u);
}

std::string PlayerListStore::formatBanTimestamp(
    std::chrono::system_clock::time_point tp) {
  const std::time_t tt = std::chrono::system_clock::to_time_t(tp);
  std::tm tmUtc{};
#ifdef _WIN32
  gmtime_s(&tmUtc, &tt);
#else
  gmtime_r(&tt, &tmUtc);
#endif
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d +0000",
                tmUtc.tm_year + 1900, tmUtc.tm_mon + 1, tmUtc.tm_mday,
                tmUtc.tm_hour, tmUtc.tm_min, tmUtc.tm_sec);
  return std::string(buf);
}

std::optional<std::chrono::system_clock::time_point>
PlayerListStore::parseBanTimestamp(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
    text.remove_prefix(1);
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
    text.remove_suffix(1);
  if (text.empty() || equalsIgnoreCase(text, "forever"))
    return std::nullopt;
  // Format: "yyyy-MM-dd HH:mm:ss +0000" (25 chars)
  if (text.size() < 19)
    return std::nullopt;
  int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
  if (std::sscanf(std::string(text.substr(0, 19)).c_str(),
                  "%4d-%2d-%2d %2d:%2d:%2d", &year, &mon, &day, &hour, &min,
                  &sec) != 6) {
    return std::nullopt;
  }
  std::tm tmVal{};
  tmVal.tm_year = year - 1900;
  tmVal.tm_mon = mon - 1;
  tmVal.tm_mday = day;
  tmVal.tm_hour = hour;
  tmVal.tm_min = min;
  tmVal.tm_sec = sec;
  tmVal.tm_isdst = 0;
  std::int64_t epoch = timegmPortable(&tmVal);
  if (epoch < 0)
    return std::nullopt;
  if (text.size() > 19) {
    std::string_view tz = text.substr(19);
    while (!tz.empty() && std::isspace(static_cast<unsigned char>(tz.front())))
      tz.remove_prefix(1);
    if (tz.size() == 5 && (tz[0] == '+' || tz[0] == '-') &&
        std::isdigit(static_cast<unsigned char>(tz[1])) &&
        std::isdigit(static_cast<unsigned char>(tz[2])) &&
        std::isdigit(static_cast<unsigned char>(tz[3])) &&
        std::isdigit(static_cast<unsigned char>(tz[4]))) {
      const int tzHours = (tz[1] - '0') * 10 + (tz[2] - '0');
      const int tzMins = (tz[3] - '0') * 10 + (tz[4] - '0');
      const int offsetSecs = (tzHours * 60 + tzMins) * 60;
      epoch += (tz[0] == '+') ? -offsetSecs : offsetSecs;
    }
  }
  return std::chrono::system_clock::from_time_t(static_cast<std::time_t>(epoch));
}

void PlayerListStore::emitWarning(std::string message) {
  lastLoadWarnings_.push_back(message);
  if (warningCallback_) {
    warningCallback_(message);
  } else {
    std::cerr << "[PlayerListStore/WARN]: " << message << '\n';
  }
}

bool PlayerListStore::setWhitelistEnabledPersistent(bool enabled,
                                                    std::string *outError) {
  whitelistEnabled_ = enabled;
  if (propertiesPath_.empty())
    return true;
  try {
    ServerProperties diskProps;
    std::error_code ec;
    if (std::filesystem::exists(propertiesPath_, ec) && !ec) {
      diskProps = ServerProperties::load(propertiesPath_);
    }
    diskProps.whiteList = enabled;
    diskProps.save(propertiesPath_, propertiesWriteMode_);
    return true;
  } catch (const std::exception &ex) {
    std::string msg = "Failed to persist white-list=" +
                      std::string(enabled ? "true" : "false") + " to " +
                      propertiesPath_.string() + ": " + ex.what();
    if (outError)
      *outError = msg;
    emitWarning(std::move(msg));
    return false;
  }
}

void PlayerListStore::loadAll(bool createMissing) {
  lastLoadWarnings_.clear();
  loadOps(createMissing);
  loadWhitelist(createMissing);
  loadBannedPlayers(createMissing);
  loadBannedIps(createMissing);
  loadUserCache();
}

void PlayerListStore::saveAll() const {
  saveOps();
  saveWhitelist();
  saveBannedPlayers();
  saveBannedIps();
}

void PlayerListStore::loadOps(bool createMissing) {
  ops_.clear();
  if (directory_.empty())
    return;
  const auto path = opsPath();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    if (createMissing) {
      try {
        saveOps();
      } catch (const std::exception &ex) {
        emitWarning("Failed to create operators list (" + path.string() +
                    "): " + ex.what());
      }
    }
    return;
  }
  try {
    const JsonDoc doc = readJsonArrayFile(path);
    if (!doc || !doc.root().isArray())
      return;
    for (JsonVal el : doc.root().items()) {
      if (!el.isObject())
        continue;
      const auto rawUuid = jsonStringField(el, "uuid");
      const auto name = jsonStringField(el, "name");
      if (!rawUuid || !name)
        continue;
      const auto normUuid = normalizeUuid(*rawUuid);
      if (!normUuid)
        continue;
      OpEntry entry;
      entry.uuid = *normUuid;
      entry.name = *name;
      // Aligns with 26.1 ServerOpListEntry.java:19: missing "level" defaults to PermissionLevel.ALL (0).
      entry.level = std::clamp(jsonIntField(el, "level").value_or(0), 0, 4);
      entry.bypassesPlayerLimit =
          jsonBoolField(el, "bypassesPlayerLimit").value_or(false);
      ops_.push_back(std::move(entry));
    }
  } catch (const std::exception &ex) {
    ops_.clear();
    emitWarning("Failed to load operators list (" + path.string() +
                "): " + ex.what());
  }
}

void PlayerListStore::saveOps() const {
  if (directory_.empty())
    return;
  JsonMutDoc doc;
  JsonMutVal arr = doc.makeArray();
  for (const auto &entry : ops_) {
    JsonMutVal obj = doc.makeObject();
    obj.putString("uuid", entry.uuid);
    obj.putString("name", entry.name);
    obj.putInt("level", entry.level);
    obj.putBool("bypassesPlayerLimit", entry.bypassesPlayerLimit);
    arr.push(obj);
  }
  doc.setRoot(arr);
  writeJsonArrayAtomic(opsPath(), doc);
}

void PlayerListStore::loadWhitelist(bool createMissing) {
  whitelist_.clear();
  if (directory_.empty())
    return;
  const auto path = whitelistPath();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    if (createMissing) {
      try {
        saveWhitelist();
      } catch (const std::exception &ex) {
        emitWarning("Failed to create white-list (" + path.string() +
                    "): " + ex.what());
      }
    }
    return;
  }
  try {
    const JsonDoc doc = readJsonArrayFile(path);
    if (!doc || !doc.root().isArray())
      return;
    for (JsonVal el : doc.root().items()) {
      if (!el.isObject())
        continue;
      const auto rawUuid = jsonStringField(el, "uuid");
      const auto name = jsonStringField(el, "name");
      if (!rawUuid || !name)
        continue;
      const auto normUuid = normalizeUuid(*rawUuid);
      if (!normUuid)
        continue;
      whitelist_.push_back(WhitelistEntry{*normUuid, *name});
    }
  } catch (const std::exception &ex) {
    whitelist_.clear();
    emitWarning("Failed to load white-list (" + path.string() +
                "): " + ex.what());
  }
}

void PlayerListStore::saveWhitelist() const {
  if (directory_.empty())
    return;
  JsonMutDoc doc;
  JsonMutVal arr = doc.makeArray();
  for (const auto &entry : whitelist_) {
    JsonMutVal obj = doc.makeObject();
    obj.putString("uuid", entry.uuid);
    obj.putString("name", entry.name);
    arr.push(obj);
  }
  doc.setRoot(arr);
  writeJsonArrayAtomic(whitelistPath(), doc);
}

void PlayerListStore::loadBannedPlayers(bool createMissing) {
  bannedPlayers_.clear();
  if (directory_.empty())
    return;
  const auto path = bannedPlayersPath();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    if (createMissing) {
      try {
        saveBannedPlayers();
      } catch (const std::exception &ex) {
        emitWarning("Failed to create user banlist (" + path.string() +
                    "): " + ex.what());
      }
    }
    return;
  }
  try {
    const JsonDoc doc = readJsonArrayFile(path);
    if (!doc || !doc.root().isArray())
      return;
    const auto now = std::chrono::system_clock::now();
    bool removedExpired = false;
    for (JsonVal el : doc.root().items()) {
      if (!el.isObject())
        continue;
      const auto rawUuid = jsonStringField(el, "uuid");
      const auto name = jsonStringField(el, "name");
      if (!rawUuid || !name)
        continue;
      const auto normUuid = normalizeUuid(*rawUuid);
      if (!normUuid)
        continue;
      PlayerBanEntry entry;
      entry.uuid = *normUuid;
      entry.name = *name;
      if (auto createdStr = jsonStringField(el, "created")) {
        entry.created = parseBanTimestamp(*createdStr).value_or(now);
      } else {
        entry.created = now;
      }
      entry.source = jsonStringField(el, "source").value_or("(Unknown)");
      if (auto expStr = jsonStringField(el, "expires"))
        entry.expires = parseBanTimestamp(*expStr);
      entry.reason = jsonStringField(el, "reason");
      if (isExpired(entry.expires, now)) {
        removedExpired = true;
        continue;
      }
      bannedPlayers_.push_back(std::move(entry));
    }
    if (removedExpired) {
      try {
        saveBannedPlayers();
      } catch (const std::exception &ex) {
        emitWarning("Failed to save user banlist (" + path.string() +
                    "): " + ex.what());
      }
    }
  } catch (const std::exception &ex) {
    bannedPlayers_.clear();
    emitWarning("Failed to load user banlist (" + path.string() +
                "): " + ex.what());
  }
}

void PlayerListStore::saveBannedPlayers() const {
  if (directory_.empty())
    return;
  JsonMutDoc doc;
  JsonMutVal arr = doc.makeArray();
  for (const auto &entry : bannedPlayers_) {
    JsonMutVal obj = doc.makeObject();
    obj.putString("uuid", entry.uuid);
    obj.putString("name", entry.name);
    obj.putString("created", formatBanTimestamp(entry.created));
    obj.putString("source", entry.source);
    obj.putString("expires", entry.expires ? formatBanTimestamp(*entry.expires)
                                           : std::string("forever"));
    if (entry.reason.has_value())
      obj.putString("reason", *entry.reason);
    arr.push(obj);
  }
  doc.setRoot(arr);
  writeJsonArrayAtomic(bannedPlayersPath(), doc);
}

void PlayerListStore::loadBannedIps(bool createMissing) {
  bannedIps_.clear();
  if (directory_.empty())
    return;
  const auto path = bannedIpsPath();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec) {
    if (createMissing) {
      try {
        saveBannedIps();
      } catch (const std::exception &ex) {
        emitWarning("Failed to create ip banlist (" + path.string() +
                    "): " + ex.what());
      }
    }
    return;
  }
  try {
    const JsonDoc doc = readJsonArrayFile(path);
    if (!doc || !doc.root().isArray())
      return;
    const auto now = std::chrono::system_clock::now();
    bool removedExpired = false;
    for (JsonVal el : doc.root().items()) {
      if (!el.isObject())
        continue;
      const auto rawIp = jsonStringField(el, "ip");
      if (!rawIp || rawIp->empty())
        continue;
      IpBanEntry entry;
      entry.ip = normalizeIpAddress(*rawIp);
      if (auto createdStr = jsonStringField(el, "created")) {
        entry.created = parseBanTimestamp(*createdStr).value_or(now);
      } else {
        entry.created = now;
      }
      entry.source = jsonStringField(el, "source").value_or("(Unknown)");
      if (auto expStr = jsonStringField(el, "expires"))
        entry.expires = parseBanTimestamp(*expStr);
      entry.reason = jsonStringField(el, "reason");
      if (isExpired(entry.expires, now)) {
        removedExpired = true;
        continue;
      }
      bannedIps_.push_back(std::move(entry));
    }
    if (removedExpired) {
      try {
        saveBannedIps();
      } catch (const std::exception &ex) {
        emitWarning("Failed to save ip banlist (" + path.string() +
                    "): " + ex.what());
      }
    }
  } catch (const std::exception &ex) {
    bannedIps_.clear();
    emitWarning("Failed to load ip banlist (" + path.string() +
                "): " + ex.what());
  }
}

void PlayerListStore::saveBannedIps() const {
  if (directory_.empty())
    return;
  JsonMutDoc doc;
  JsonMutVal arr = doc.makeArray();
  for (const auto &entry : bannedIps_) {
    JsonMutVal obj = doc.makeObject();
    obj.putString("ip", entry.ip);
    obj.putString("created", formatBanTimestamp(entry.created));
    obj.putString("source", entry.source);
    obj.putString("expires", entry.expires ? formatBanTimestamp(*entry.expires)
                                           : std::string("forever"));
    if (entry.reason.has_value())
      obj.putString("reason", *entry.reason);
    arr.push(obj);
  }
  doc.setRoot(arr);
  writeJsonArrayAtomic(bannedIpsPath(), doc);
}

void PlayerListStore::loadUserCache() {
  userCache_.clear();
  if (directory_.empty())
    return;
  const auto path = userCachePath();
  std::error_code ec;
  if (!std::filesystem::exists(path, ec) || ec)
    return;
  try {
    const JsonDoc doc = readJsonArrayFile(path);
    if (!doc || !doc.root().isArray())
      return;
    const auto now = std::chrono::system_clock::now();
    for (JsonVal el : doc.root().items()) {
      if (!el.isObject())
        continue;
      const auto rawUuid = jsonStringField(el, "uuid");
      const auto name = jsonStringField(el, "name");
      if (!rawUuid || !name || name->empty())
        continue;
      const auto normUuid = normalizeUuid(*rawUuid);
      if (!normUuid)
        continue;
      CachedProfile entry;
      entry.uuid = *normUuid;
      entry.name = *name;
      if (auto expStr = jsonStringField(el, "expiresOn")) {
        entry.expiresOn = parseBanTimestamp(*expStr);
      }
      if (isExpired(entry.expiresOn, now))
        continue;
      userCache_.push_back(std::move(entry));
    }
  } catch (const std::exception &ex) {
    userCache_.clear();
    emitWarning("Failed to load profile cache (" + path.string() +
                "): " + ex.what());
  }
}

void PlayerListStore::saveUserCache() const {
  if (directory_.empty())
    return;
  JsonMutDoc doc;
  JsonMutVal arr = doc.makeArray();
  constexpr std::size_t kMaxCacheEntries = 1000;
  const std::size_t limit = std::min(userCache_.size(), kMaxCacheEntries);
  for (std::size_t i = 0; i < limit; ++i) {
    const auto &entry = userCache_[i];
    JsonMutVal obj = doc.makeObject();
    obj.putString("name", entry.name);
    obj.putString("uuid", entry.uuid);
    if (entry.expiresOn.has_value()) {
      obj.putString("expiresOn", formatBanTimestamp(*entry.expiresOn));
    } else {
      obj.putString(
          "expiresOn",
          formatBanTimestamp(std::chrono::system_clock::now() +
                             std::chrono::hours(24 * 30)));
    }
    arr.push(obj);
  }
  doc.setRoot(arr);
  writeJsonArrayAtomic(userCachePath(), doc);
}

void PlayerListStore::cacheUserProfile(std::string uuid, std::string name,
                                       bool persist) {
  if (name.empty())
    return;
  const auto normUuid = normalizeUuid(uuid);
  if (!normUuid)
    return;
  const auto now = std::chrono::system_clock::now();
  const auto exp = now + std::chrono::hours(24 * 30);
  std::erase_if(userCache_, [&](const CachedProfile &entry) {
    return entry.uuid == *normUuid || equalsIgnoreCase(entry.name, name);
  });
  userCache_.insert(userCache_.begin(),
                    CachedProfile{*normUuid, std::move(name), exp});
  constexpr std::size_t kMaxCacheEntries = 1000;
  if (userCache_.size() > kMaxCacheEntries)
    userCache_.resize(kMaxCacheEntries);
  if (persist && !directory_.empty()) {
    try {
      saveUserCache();
    } catch (const std::exception &ex) {
      emitWarning("Failed to save profile cache (" + userCachePath().string() +
                  "): " + ex.what());
    }
  }
}

std::optional<ResolvedProfile>
PlayerListStore::findCachedProfile(std::string_view nameOrUuid) const {
  if (nameOrUuid.empty())
    return std::nullopt;
  const auto normUuid = normalizeUuid(nameOrUuid);
  const auto now = std::chrono::system_clock::now();
  for (const auto &entry : userCache_) {
    if (isExpired(entry.expiresOn, now))
      continue;
    if ((normUuid && entry.uuid == *normUuid) ||
        equalsIgnoreCase(entry.name, nameOrUuid)) {
      return ResolvedProfile{entry.uuid, entry.name};
    }
  }
  for (const auto &entry : ops_) {
    if ((normUuid && entry.uuid == *normUuid) ||
        equalsIgnoreCase(entry.name, nameOrUuid)) {
      return ResolvedProfile{entry.uuid, entry.name};
    }
  }
  for (const auto &entry : whitelist_) {
    if ((normUuid && entry.uuid == *normUuid) ||
        equalsIgnoreCase(entry.name, nameOrUuid)) {
      return ResolvedProfile{entry.uuid, entry.name};
    }
  }
  for (const auto &entry : bannedPlayers_) {
    if (isExpired(entry.expires, now))
      continue;
    if ((normUuid && entry.uuid == *normUuid) ||
        equalsIgnoreCase(entry.name, nameOrUuid)) {
      return ResolvedProfile{entry.uuid, entry.name};
    }
  }
  return std::nullopt;
}

std::optional<ResolvedProfile> PlayerListStore::resolveProfile(
    std::string_view nameOrUuid, bool onlineMode,
    std::span<const ResolvedProfile> onlinePlayers) const {
  if (nameOrUuid.empty())
    return std::nullopt;
  const auto normUuid = normalizeUuid(nameOrUuid);

  // 1) Currently online players
  for (const auto &online : onlinePlayers) {
    const auto onlineUuid = normalizeUuid(online.uuid);
    if ((normUuid && onlineUuid && *onlineUuid == *normUuid) ||
        (!online.name.empty() && equalsIgnoreCase(online.name, nameOrUuid))) {
      return ResolvedProfile{onlineUuid.value_or(online.uuid), online.name};
    }
  }

  // 2) Known cached profiles (`usercache.json`, `ops.json`, `whitelist.json`, `banned-players.json`)
  if (auto cached = findCachedProfile(nameOrUuid))
    return cached;

  // 3) Offline mode only: compute deterministic offline UUID from player name.
  if (!onlineMode && !normUuid.has_value()) {
    return ResolvedProfile{offlineUuidString(nameOrUuid),
                           std::string(nameOrUuid)};
  }

  // 4) Online mode with unknown player: fail cleanly instead of fabricating an Offline UUID.
  return std::nullopt;
}

void PlayerListStore::pruneExpiredBans() {
  const auto now = std::chrono::system_clock::now();
  const auto erasedPlayers = std::erase_if(
      bannedPlayers_,
      [&](const PlayerBanEntry &e) { return isExpired(e.expires, now); });
  if (erasedPlayers > 0)
    saveBannedPlayers();
  const auto erasedIps = std::erase_if(
      bannedIps_,
      [&](const IpBanEntry &e) { return isExpired(e.expires, now); });
  if (erasedIps > 0)
    saveBannedIps();
}

const OpEntry *PlayerListStore::findOp(std::string_view uuid,
                                       std::string_view name) const {
  const auto norm = normalizeUuid(uuid);
  for (const auto &entry : ops_) {
    if (norm && entry.uuid == *norm)
      return &entry;
    if (!norm && !name.empty() && equalsIgnoreCase(entry.name, name))
      return &entry;
  }
  return nullptr;
}

const WhitelistEntry *
PlayerListStore::findWhitelist(std::string_view uuid,
                               std::string_view name) const {
  const auto norm = normalizeUuid(uuid);
  for (const auto &entry : whitelist_) {
    if (norm && entry.uuid == *norm)
      return &entry;
    if (!norm && !name.empty() && equalsIgnoreCase(entry.name, name))
      return &entry;
  }
  return nullptr;
}

const PlayerBanEntry *
PlayerListStore::findPlayerBan(std::string_view uuid,
                               std::string_view name) const {
  const auto norm = normalizeUuid(uuid);
  for (const auto &entry : bannedPlayers_) {
    if (norm && entry.uuid == *norm)
      return &entry;
    if (!name.empty() && equalsIgnoreCase(entry.name, name) &&
        (!norm || entry.uuid.empty())) {
      return &entry;
    }
  }
  return nullptr;
}

const IpBanEntry *PlayerListStore::findIpBan(std::string_view ip) const {
  const std::string normalized = normalizeIpAddress(ip);
  if (normalized.empty())
    return nullptr;
  for (const auto &entry : bannedIps_) {
    if (entry.ip == normalized)
      return &entry;
  }
  return nullptr;
}

std::optional<std::string>
PlayerListStore::canPlayerLogin(std::string_view uuid, std::string_view name,
                                std::string_view ip, int currentOnlineCount) {
  pruneExpiredBans();
  if (const PlayerBanEntry *ban = findPlayerBan(uuid, name)) {
    std::string msg = "You are banned from this server.\nReason: ";
    msg += ban->reason.value_or("Banned by an operator.");
    if (ban->expires) {
      msg += "\nYour ban will be removed on ";
      msg += formatBanTimestamp(*ban->expires);
    }
    return msg;
  }
  if (whitelistEnabled_ && !isOp(uuid, name) && !isWhitelisted(uuid, name)) {
    return std::string("You are not white-listed on this server!");
  }
  if (const IpBanEntry *ipBan = findIpBan(ip)) {
    std::string msg = "Your IP address is banned from this server.\nReason: ";
    msg += ipBan->reason.value_or("Banned by an operator.");
    if (ipBan->expires) {
      msg += "\nYour ban will be removed on ";
      msg += formatBanTimestamp(*ipBan->expires);
    }
    return msg;
  }
  if (currentOnlineCount >= maxPlayers_ && !canBypassPlayerLimit(uuid, name)) {
    return std::string("The server is full!");
  }
  return std::nullopt;
}

int PlayerListStore::opLevel(std::string_view uuid,
                             std::string_view name) const {
  const OpEntry *entry = findOp(uuid, name);
  return entry ? std::clamp(entry->level, 0, 4) : 0;
}

bool PlayerListStore::isOp(std::string_view uuid,
                           std::string_view name) const {
  return findOp(uuid, name) != nullptr;
}

bool PlayerListStore::canBypassPlayerLimit(std::string_view uuid,
                                           std::string_view name) const {
  const OpEntry *entry = findOp(uuid, name);
  return entry && entry->bypassesPlayerLimit;
}

bool PlayerListStore::isWhitelisted(std::string_view uuid,
                                    std::string_view name) const {
  return findWhitelist(uuid, name) != nullptr;
}

bool PlayerListStore::isPlayerBanned(std::string_view uuid,
                                     std::string_view name) {
  pruneExpiredBans();
  return findPlayerBan(uuid, name) != nullptr;
}

bool PlayerListStore::isIpBanned(std::string_view ip) {
  pruneExpiredBans();
  return findIpBan(ip) != nullptr;
}

std::string resolveUuidOrOffline(std::string_view uuid, std::string_view name) {
  if (auto norm = PlayerListStore::normalizeUuid(uuid))
    return *norm;
  return PlayerListStore::offlineUuidString(name);
}

bool PlayerListStore::addOp(std::string uuid, std::string name, int level,
                            bool bypassesPlayerLimit) {
  const int resolvedLevel =
      level < 0 ? defaultOpLevel_ : std::clamp(level, 0, 4);
  std::string normUuid = resolveUuidOrOffline(uuid, name);
  if (name.empty())
    return false;
  for (auto &entry : ops_) {
    if (entry.uuid == normUuid || equalsIgnoreCase(entry.name, name)) {
      if (entry.uuid == normUuid && entry.name == name &&
          entry.level == resolvedLevel &&
          entry.bypassesPlayerLimit == bypassesPlayerLimit) {
        return false;
      }
      entry.uuid = normUuid;
      entry.name = std::move(name);
      entry.level = resolvedLevel;
      entry.bypassesPlayerLimit = bypassesPlayerLimit;
      saveOps();
      return true;
    }
  }
  ops_.push_back(OpEntry{std::move(normUuid), std::move(name), resolvedLevel,
                         bypassesPlayerLimit});
  saveOps();
  return true;
}

bool PlayerListStore::removeOp(std::string_view uuidOrName) {
  const auto norm = normalizeUuid(uuidOrName);
  const std::size_t removed = std::erase_if(ops_, [&](const OpEntry &entry) {
    if (norm && entry.uuid == *norm)
      return true;
    return equalsIgnoreCase(entry.name, uuidOrName);
  });
  if (removed > 0) {
    saveOps();
    return true;
  }
  return false;
}

bool PlayerListStore::addWhitelist(std::string uuid, std::string name) {
  if (name.empty())
    return false;
  std::string normUuid = resolveUuidOrOffline(uuid, name);
  for (auto &entry : whitelist_) {
    if (entry.uuid == normUuid || equalsIgnoreCase(entry.name, name)) {
      if (entry.uuid == normUuid && entry.name == name)
        return false;
      entry.uuid = std::move(normUuid);
      entry.name = std::move(name);
      saveWhitelist();
      return true;
    }
  }
  whitelist_.push_back(WhitelistEntry{std::move(normUuid), std::move(name)});
  saveWhitelist();
  return true;
}

bool PlayerListStore::removeWhitelist(std::string_view uuidOrName) {
  const auto norm = normalizeUuid(uuidOrName);
  const std::size_t removed =
      std::erase_if(whitelist_, [&](const WhitelistEntry &entry) {
        if (norm && entry.uuid == *norm)
          return true;
        return equalsIgnoreCase(entry.name, uuidOrName);
      });
  if (removed > 0) {
    saveWhitelist();
    return true;
  }
  return false;
}

bool PlayerListStore::banPlayer(
    std::string uuid, std::string name, std::optional<std::string> reason,
    std::string source,
    std::optional<std::chrono::system_clock::time_point> expires) {
  if (name.empty() && uuid.empty())
    return false;
  std::string normUuid = resolveUuidOrOffline(uuid, name);
  if (source.empty())
    source = "(Unknown)";
  const auto now = std::chrono::system_clock::now();
  for (auto &entry : bannedPlayers_) {
    if (entry.uuid == normUuid ||
        (!name.empty() && equalsIgnoreCase(entry.name, name))) {
      entry.uuid = std::move(normUuid);
      if (!name.empty())
        entry.name = std::move(name);
      entry.created = now;
      entry.source = std::move(source);
      entry.expires = expires;
      entry.reason = std::move(reason);
      saveBannedPlayers();
      return true;
    }
  }
  bannedPlayers_.push_back(PlayerBanEntry{std::move(normUuid), std::move(name),
                                          now, std::move(source), expires,
                                          std::move(reason)});
  saveBannedPlayers();
  return true;
}

bool PlayerListStore::pardonPlayer(std::string_view uuidOrName) {
  const auto norm = normalizeUuid(uuidOrName);
  const std::size_t removed =
      std::erase_if(bannedPlayers_, [&](const PlayerBanEntry &entry) {
        if (norm && entry.uuid == *norm)
          return true;
        return equalsIgnoreCase(entry.name, uuidOrName);
      });
  if (removed > 0) {
    saveBannedPlayers();
    return true;
  }
  return false;
}

bool PlayerListStore::banIp(
    std::string ip, std::optional<std::string> reason, std::string source,
    std::optional<std::chrono::system_clock::time_point> expires) {
  std::string normalized = normalizeIpAddress(ip);
  if (normalized.empty())
    return false;
  if (source.empty())
    source = "(Unknown)";
  const auto now = std::chrono::system_clock::now();
  for (auto &entry : bannedIps_) {
    if (entry.ip == normalized) {
      entry.created = now;
      entry.source = std::move(source);
      entry.expires = expires;
      entry.reason = std::move(reason);
      saveBannedIps();
      return true;
    }
  }
  bannedIps_.push_back(IpBanEntry{std::move(normalized), now, std::move(source),
                                  expires, std::move(reason)});
  saveBannedIps();
  return true;
}

bool PlayerListStore::pardonIp(std::string_view ip) {
  const std::string normalized = normalizeIpAddress(ip);
  if (normalized.empty())
    return false;
  const std::size_t removed = std::erase_if(
      bannedIps_, [&](const IpBanEntry &entry) { return entry.ip == normalized; });
  if (removed > 0) {
    saveBannedIps();
    return true;
  }
  return false;
}

const std::vector<PlayerBanEntry> &PlayerListStore::bannedPlayers() {
  pruneExpiredBans();
  return bannedPlayers_;
}

const std::vector<IpBanEntry> &PlayerListStore::bannedIps() {
  pruneExpiredBans();
  return bannedIps_;
}

} // namespace tuff::net
