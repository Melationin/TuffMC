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
#include <vector>

namespace tuff::net {

/// `server.properties` 写回策略。
enum class PropertiesWriteMode : std::uint8_t {
  /// 保留原始注释、空白行、键顺序与未知键，仅更新修改项并追加缺失默认值。
  Preserve,
  /// 对齐 Java `Properties.store`，按时间戳注释与键排序整体重写。
  Vanilla,
};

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
  bool hardcore = false;
  bool broadcastConsoleToOps = true;
  int maxWorldSize = 29999984;
  int pauseWhenEmptySeconds = 60;
  bool acceptsTransfers = false;
  std::string initialEnabledPacks = "vanilla";
  std::string initialDisabledPacks;

  /// 未在以上显式字段中建模的其他键值对，用于在读入后写回时无损保留。
  std::map<std::string, std::string> extraProperties;

  /// 读入时的规范化源文本（用于 `PropertiesWriteMode::Preserve` 保注释写回）。
  std::optional<std::string> sourceText;

  /// 解析标准 Java `.properties` 文本并填充当前对象（未出现字段保留默认值）。
  static ServerProperties parse(std::string_view text);

  /// 序列化为标准 Java `.properties` 文本（默认采用 `Preserve` 模式）。
  std::string serialize() const;

  /// 按指定写回模式序列化为标准 Java `.properties` 文本。
  std::string serialize(PropertiesWriteMode mode) const;

  /// 从磁盘读取 `server.properties`（先试 UTF-8，失败回退 ISO-8859-1）；文件不存在时抛出 `std::runtime_error`。
  static ServerProperties load(const std::filesystem::path &path);

  /// 若文件存在则读取；若不存在则按默认配置新建并写盘后返回。
  static ServerProperties loadOrCreate(const std::filesystem::path &path,
                                       PropertiesWriteMode mode = PropertiesWriteMode::Preserve);

  /// 将当前配置写回磁盘（创建必要的父目录并覆盖目标文件）。
  void save(const std::filesystem::path &path,
            PropertiesWriteMode mode = PropertiesWriteMode::Preserve) const;

  /// 按 Java `WorldOptions.parseSeed` 规则解析任意种子字符串（空串返回 `std::nullopt`）。
  static std::optional<std::int64_t> parseLevelSeed(std::string_view rawSeed);

  /// 按 Java `String.hashCode()`（UTF-16 码元序列，int32 环绕）计算哈希。
  static std::int32_t javaStringHashCodeUtf16(std::string_view utf8);

  /// 使用 `std::random_device` 生成 64 位随机世界种子（新世界留空 `level-seed` 时调用）。
  static std::int64_t generateRandomSeed();

  /// 按 Java `WorldOptions.parseSeed` 规则解析 `level-seed`（空串返回 `std::nullopt`）。
  std::optional<std::int64_t> parsedLevelSeed() const;

  /// 按 `DedicatedServerProperties.COMMA_SPLITTER` 拆分逗号分隔的数据包 ID 列表（去除首尾空白并忽略空项）。
  static std::vector<std::string> splitPackList(std::string_view csv);
  std::vector<std::string> parsedInitialEnabledPacks() const;
  std::vector<std::string> parsedInitialDisabledPacks() const;

  /// 返回 26.1 原版 `server.properties` 全部已知键集合。
  static const std::vector<std::string_view> &knownVanillaKeys();

  /// 判断键名是否属于原版 `server.properties` 键空间。
  static bool isKnownVanillaKey(std::string_view key);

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
