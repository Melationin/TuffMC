#pragma once
/// @file player_list_store.hpp
/// @brief DedicatedPlayerList 管理员与准入名单持久化（`ops.json`、`whitelist.json`、`banned-players.json`、`banned-ips.json`）。
///
/// 源码对照：`DedicatedPlayerList.java`、`StoredUserList.java`、`ServerOpList.java`、
/// `UserWhiteList.java`、`UserBanList.java`、`IpBanList.java`、`PlayerList.java`。

#include "tuff/network/server_properties.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff::net {

struct OpEntry {
  std::string uuid;
  std::string name;
  int level = 4;
  bool bypassesPlayerLimit = false;
  bool operator==(const OpEntry &) const = default;
};

struct WhitelistEntry {
  std::string uuid;
  std::string name;
  bool operator==(const WhitelistEntry &) const = default;
};

struct PlayerBanEntry {
  std::string uuid;
  std::string name;
  std::chrono::system_clock::time_point created{};
  std::string source = "Server";
  std::optional<std::chrono::system_clock::time_point> expires;
  std::optional<std::string> reason;
};

struct IpBanEntry {
  std::string ip;
  std::chrono::system_clock::time_point created{};
  std::string source = "Server";
  std::optional<std::chrono::system_clock::time_point> expires;
  std::optional<std::string> reason;
};

struct CachedProfile {
  std::string uuid;
  std::string name;
  std::optional<std::chrono::system_clock::time_point> expiresOn;
  bool operator==(const CachedProfile &) const = default;
};

struct ResolvedProfile {
  std::string uuid;
  std::string name;
  bool operator==(const ResolvedProfile &) const = default;
};

/// 管理 `ops.json`、`whitelist.json`、`banned-players.json`、`banned-ips.json` 的读取、写入与登录准入校验。
class PlayerListStore {
public:
  PlayerListStore() = default;
  explicit PlayerListStore(std::filesystem::path directory);

  void setDirectory(std::filesystem::path directory) {
    directory_ = std::move(directory);
  }
  const std::filesystem::path &directory() const noexcept { return directory_; }

  void setWhitelistEnabled(bool enabled) noexcept {
    whitelistEnabled_ = enabled;
  }
  bool whitelistEnabled() const noexcept { return whitelistEnabled_; }

  void setPropertiesPath(std::filesystem::path path,
                         PropertiesWriteMode mode = PropertiesWriteMode::Preserve) {
    propertiesPath_ = std::move(path);
    propertiesWriteMode_ = mode;
  }
  const std::filesystem::path &propertiesPath() const noexcept {
    return propertiesPath_;
  }
  /// 对齐 `DedicatedServer.setUsingWhitelist`：更新内存状态并在配置了 `propertiesPath_` 时
  /// 仅更新 `white-list` 键并写回 `server.properties`（保留注释与其余配置项）。
  bool setWhitelistEnabledPersistent(bool enabled,
                                     std::string *outError = nullptr);

  using WarningCallback = std::function<void(std::string_view message)>;
  void setWarningCallback(WarningCallback cb) {
    warningCallback_ = std::move(cb);
  }
  const std::vector<std::string> &lastLoadWarnings() const noexcept {
    return lastLoadWarnings_;
  }
  void clearLoadWarnings() noexcept { lastLoadWarnings_.clear(); }

  void setEnforceWhitelist(bool enforce) noexcept {
    enforceWhitelist_ = enforce;
  }
  bool enforceWhitelist() const noexcept { return enforceWhitelist_; }

  void setMaxPlayers(int maxPlayers) noexcept {
    maxPlayers_ = maxPlayers < 0 ? 0 : maxPlayers;
  }
  int maxPlayers() const noexcept { return maxPlayers_; }

  void setDefaultOpLevel(int level) noexcept;
  int defaultOpLevel() const noexcept { return defaultOpLevel_; }

  std::filesystem::path opsPath() const { return directory_ / "ops.json"; }
  std::filesystem::path whitelistPath() const {
    return directory_ / "whitelist.json";
  }
  std::filesystem::path bannedPlayersPath() const {
    return directory_ / "banned-players.json";
  }
  std::filesystem::path bannedIpsPath() const {
    return directory_ / "banned-ips.json";
  }
  std::filesystem::path userCachePath() const {
    return directory_ / "usercache.json";
  }

  /// 从 `directory_` 独立加载四份 JSON 名单与 `usercache.json`；若单份 JSON 损坏，
  /// 仅记录警告并将对应名单保持为空，不中断其余名单加载与服务端启动。
  void loadAll(bool createMissing = false);
  void saveAll() const;

  void loadOps(bool createMissing = false);
  void saveOps() const;
  void loadWhitelist(bool createMissing = false);
  void saveWhitelist() const;
  void loadBannedPlayers(bool createMissing = false);
  void saveBannedPlayers() const;
  void loadBannedIps(bool createMissing = false);
  void saveBannedIps() const;
  void loadUserCache();
  void saveUserCache() const;

  /// 记录/刷新玩家档案到 `usercache.json`（对应 `CachedUserNameToIdResolver.add`）。
  void cacheUserProfile(std::string uuid, std::string name,
                        bool persist = true);
  const std::vector<CachedProfile> &userCache() const noexcept {
    return userCache_;
  }

  /// 按 `usercache.json` -> `ops.json` -> `whitelist.json` -> `banned-players.json`
  /// 查找已知玩家档案（忽略大小写匹配用户名或规范 UUID）。
  std::optional<ResolvedProfile>
  findCachedProfile(std::string_view nameOrUuid) const;

  /// 对齐 26.1 `GameProfileArgument` / `CachedUserNameToIdResolver` 档案解析顺序：
  /// 1) 在线玩家列表；2) `usercache.json` 及已有名单条目；
  /// 3) 仅当 `onlineMode == false` 时按用户名计算离线 UUID；在线模式下未命中返回 `std::nullopt`。
  std::optional<ResolvedProfile>
  resolveProfile(std::string_view nameOrUuid, bool onlineMode,
                 std::span<const ResolvedProfile> onlinePlayers = {}) const;

  /// 对齐 `PlayerList.canPlayerLogin`：依次检查玩家封禁、白名单（OP 自动放行）、IP 封禁与人数上限。
  /// 允许登录返回 `std::nullopt`，否则返回踢出原因文本。
  std::optional<std::string> canPlayerLogin(std::string_view uuid,
                                            std::string_view name,
                                            std::string_view ip,
                                            int currentOnlineCount = 0);

  /// 返回玩家 OP 等级（0..4；未在 `ops.json` 中返回 0）。
  int opLevel(std::string_view uuid, std::string_view name = {}) const;
  /// 对齐 26.1 `PlayerList.isOp`：检查玩家是否位于 `ops.json` 列表中（即使 `level == 0` 也返回 true）。
  bool isOp(std::string_view uuid, std::string_view name = {}) const;
  bool canBypassPlayerLimit(std::string_view uuid,
                            std::string_view name = {}) const;
  bool isWhitelisted(std::string_view uuid, std::string_view name = {}) const;
  bool isPlayerBanned(std::string_view uuid, std::string_view name = {});
  bool isIpBanned(std::string_view ip);

  bool addOp(std::string uuid, std::string name, int level = -1,
             bool bypassesPlayerLimit = false);
  bool removeOp(std::string_view uuidOrName);

  bool addWhitelist(std::string uuid, std::string name);
  bool removeWhitelist(std::string_view uuidOrName);

  bool banPlayer(
      std::string uuid, std::string name,
      std::optional<std::string> reason = std::nullopt,
      std::string source = "Server",
      std::optional<std::chrono::system_clock::time_point> expires =
          std::nullopt);
  bool pardonPlayer(std::string_view uuidOrName);

  bool banIp(
      std::string ip, std::optional<std::string> reason = std::nullopt,
      std::string source = "Server",
      std::optional<std::chrono::system_clock::time_point> expires =
          std::nullopt);
  bool pardonIp(std::string_view ip);

  const std::vector<OpEntry> &ops() const noexcept { return ops_; }
  const std::vector<WhitelistEntry> &whitelist() const noexcept {
    return whitelist_;
  }
  const std::vector<PlayerBanEntry> &bannedPlayers();
  const std::vector<IpBanEntry> &bannedIps();

  /// 工具函数：将 16 字节大端 UUID 格式化为标准小写连字符形式。
  static std::string formatUuid(std::span<const std::uint8_t, 16> bytes);
  /// 工具函数：规范化 UUID 字符串（去空白并转小写，校验 8-4-4-4-12 十六进制格式）。
  static std::optional<std::string> normalizeUuid(std::string_view text);
  /// 工具函数：从 socket 地址字符串提取纯 IP（对齐 `IpBanList.getIpFromAddress`）。
  static std::string normalizeIpAddress(std::string_view rawAddress);
  /// 工具函数：计算离线玩家标准小写连字符 UUID（与 `offlineUuid(name)` 等价）。
  static std::string offlineUuidString(std::string_view name);
  /// 工具函数：格式化/解析原版 `BanListEntry` 的 `"yyyy-MM-dd HH:mm:ss Z"` 时间戳。
  static std::string
  formatBanTimestamp(std::chrono::system_clock::time_point tp);
  static std::optional<std::chrono::system_clock::time_point>
  parseBanTimestamp(std::string_view text);

private:
  void pruneExpiredBans();
  void emitWarning(std::string message);
  const OpEntry *findOp(std::string_view uuid, std::string_view name) const;
  const WhitelistEntry *findWhitelist(std::string_view uuid,
                                      std::string_view name) const;
  const PlayerBanEntry *findPlayerBan(std::string_view uuid,
                                      std::string_view name) const;
  const IpBanEntry *findIpBan(std::string_view ip) const;

  std::filesystem::path directory_;
  std::filesystem::path propertiesPath_;
  PropertiesWriteMode propertiesWriteMode_ = PropertiesWriteMode::Preserve;
  bool whitelistEnabled_ = false;
  bool enforceWhitelist_ = false;
  int maxPlayers_ = 20;
  int defaultOpLevel_ = 4;
  WarningCallback warningCallback_;
  std::vector<std::string> lastLoadWarnings_;
  std::vector<OpEntry> ops_;
  std::vector<WhitelistEntry> whitelist_;
  std::vector<PlayerBanEntry> bannedPlayers_;
  std::vector<IpBanEntry> bannedIps_;
  std::vector<CachedProfile> userCache_;
};

} // namespace tuff::net
