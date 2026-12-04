#pragma once
/// @file player_list_store.hpp
/// @brief DedicatedPlayerList 管理员与准入名单持久化（`ops.json`、`whitelist.json`、`banned-players.json`、`banned-ips.json`）。
///
/// 源码对照：`DedicatedPlayerList.java`、`StoredUserList.java`、`ServerOpList.java`、
/// `UserWhiteList.java`、`UserBanList.java`、`IpBanList.java`、`PlayerList.java`。

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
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

  /// 从 `directory_` 加载四份 JSON 名单；若 `createMissing` 为真则为缺失文件写出空数组 `[]`。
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

  /// 对齐 `PlayerList.canPlayerLogin`：依次检查玩家封禁、白名单（OP 自动放行）、IP 封禁与人数上限。
  /// 允许登录返回 `std::nullopt`，否则返回踢出原因文本。
  std::optional<std::string> canPlayerLogin(std::string_view uuid,
                                            std::string_view name,
                                            std::string_view ip,
                                            int currentOnlineCount = 0);

  /// 返回玩家 OP 等级（0..4；未在 `ops.json` 中返回 0）。
  int opLevel(std::string_view uuid, std::string_view name = {}) const;
  bool isOp(std::string_view uuid, std::string_view name = {}) const {
    return opLevel(uuid, name) > 0;
  }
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
  const OpEntry *findOp(std::string_view uuid, std::string_view name) const;
  const WhitelistEntry *findWhitelist(std::string_view uuid,
                                      std::string_view name) const;
  const PlayerBanEntry *findPlayerBan(std::string_view uuid,
                                      std::string_view name) const;
  const IpBanEntry *findIpBan(std::string_view ip) const;

  std::filesystem::path directory_;
  bool whitelistEnabled_ = false;
  bool enforceWhitelist_ = false;
  int maxPlayers_ = 20;
  int defaultOpLevel_ = 4;
  std::vector<OpEntry> ops_;
  std::vector<WhitelistEntry> whitelist_;
  std::vector<PlayerBanEntry> bannedPlayers_;
  std::vector<IpBanEntry> bannedIps_;
};

} // namespace tuff::net
