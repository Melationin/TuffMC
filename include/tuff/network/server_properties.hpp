#pragma once
/// @file server_properties.hpp
/// @brief DedicatedServer `server.properties` 配置解析与写回（对齐 26.1 `DedicatedServerProperties.java` / `Settings.java`）。

#include "tuff/world/level/engine_types.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace tuff::net {

/// 对齐 26.1 `net.minecraft.server.dedicated.DedicatedServerProperties` 的服务端配置项。
struct ServerProperties {
  int serverPort = 25565;
  std::string serverIp;
  int maxPlayers = 20;
  std::string motd = "A Minecraft Server";
  bool onlineMode = true;
  int viewDistance = 10;
  int simulationDistance = 10;
  bool whiteList = false;
  bool enforceWhitelist = false;
  Difficulty difficulty = Difficulty::Easy;
  int gamemode = 0; // 0=survival, 1=creative, 2=adventure, 3=spectator
  bool pvp = true;
  bool allowFlight = false;
  int spawnProtection = 16;
  std::string levelSeed;
  std::string levelName = "world";
  bool enableCommandBlock = false;
  int networkCompressionThreshold = 256;
  int functionPermissionLevel = 2;
  int opPermissionLevel = 4;
  bool enforceSecureProfile = true;

  /// 未在以上显式字段中建模的其他键值对，用于在读入后写回时无损保留。
  std::map<std::string, std::string> extraProperties;

  /// 解析标准 Java `.properties` 文本并填充当前对象（未出现字段保留默认值）。
  static ServerProperties parse(std::string_view text);

  /// 序列化为标准 Java `.properties` 文本。
  std::string serialize() const;

  /// 从磁盘读取 `server.properties`；文件不存在时抛出 `std::runtime_error`。
  static ServerProperties load(const std::filesystem::path &path);

  /// 若文件存在则读取并补全缺失默认值；若不存在则按默认配置新建并写盘后返回。
  static ServerProperties loadOrCreate(const std::filesystem::path &path);

  /// 将当前配置写回磁盘（创建必要的父目录并覆盖目标文件）。
  void save(const std::filesystem::path &path) const;

  /// 按 Java `WorldOptions.parseSeed` 规则解析 `level-seed`（空串返回 `std::nullopt`）。
  std::optional<std::int64_t> parsedLevelSeed() const;

  /// 将键值对映射为标准字符串（`server-port` -> `"25565"` 等）。
  std::map<std::string, std::string> toRawMap() const;

  /// 从原始键值映射恢复配置（未知键保留至 `extraProperties`）。
  static ServerProperties fromRawMap(const std::map<std::string, std::string> &raw);
};

/// 解析标准 Java `.properties` 格式键值对文本（支持 `#`/`!` 注释、行尾 `\` 续行、转义与 `\uXXXX`）。
std::map<std::string, std::string> parseJavaProperties(std::string_view text);

/// 将键值映射序列化为标准 Java `.properties` 文本。
std::string writeJavaProperties(const std::map<std::string, std::string> &entries,
                                std::string_view headerComment = "Minecraft server properties");

} // namespace tuff::net
