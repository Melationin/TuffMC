#pragma once
/// @file boss_bar.hpp
/// @brief 原版 26.1 自定义 BossBar 数据模型与按 World 隔离的轻量存储（`CustomBossBar` / `BossBarManager`）。
///
/// 对齐 `net.minecraft.world.BossEvent` 与 `net.minecraft.server.bossevents.CustomBossEvents`；
/// 严格隶属 `tuff_core`，不引入任何 `tuff/network/*` 头文件，也不修改 `world.hpp`。

#include "tuff/core/nbt.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

class World;
struct WorldObservers;

/// 对齐 `net.minecraft.world.BossEvent.BossBarColor` 枚举序数（线格式 VarInt 0..6）。
enum class BossBarColor : std::uint8_t {
  Pink = 0,
  Blue = 1,
  Red = 2,
  Green = 3,
  Yellow = 4,
  Purple = 5,
  White = 6,
};

/// 对齐 `net.minecraft.world.BossEvent.BossBarOverlay` 枚举序数（线格式 VarInt 0..4）。
enum class BossBarOverlay : std::uint8_t {
  Progress = 0,
  Notched6 = 1,
  Notched10 = 2,
  Notched12 = 3,
  Notched20 = 4,
};

/// 单个自定义 BossBar 实例（对齐 `CustomBossEvent`）。
struct CustomBossBar {
  std::string id;
  std::array<std::int32_t, 4> uuidWords{};
  nbt::Tag name;
  std::string displayText;
  BossBarColor color = BossBarColor::White;
  BossBarOverlay overlay = BossBarOverlay::Progress;
  int value = 0;
  int max = 100;
  bool visible = true;
  bool darkenScreen = false;
  bool playMusic = false;
  bool createWorldFog = false;
  /// 持久化成员集合：存储玩家规范小写连字符 UUID 字符串（对齐 `CustomBossEvent.players`）。
  std::set<std::string> players;

  float progress() const noexcept;
  bool hasPlayerUuid(const std::array<std::int32_t, 4> &uuid) const;
  bool addPlayerUuid(const std::array<std::int32_t, 4> &uuid);
  bool removePlayerUuid(const std::array<std::int32_t, 4> &uuid);
};

std::string formatBossBarUuid(const std::array<std::int32_t, 4> &words);
bool parseBossBarUuid(std::string_view text,
                      std::array<std::int32_t, 4> &outWords);

/// 管理服务器级（或单 `World` 下）所有通过 `/bossbar` 创建的自定义 BossBar。
class BossBarManager {
public:
  /// 观察者操作码：0..5 对齐 ClientboundBossEventPacket 操作类型，6 表示玩家可见集合同步。
  static constexpr std::uint8_t kOpSyncPlayers = 6;

  CustomBossBar *create(std::string id, nbt::Tag nameComponent,
                        std::string displayText);
  bool remove(std::string_view id);
  CustomBossBar *get(std::string_view id);
  const CustomBossBar *get(std::string_view id) const;
  std::vector<const CustomBossBar *> list() const;
  std::size_t size() const noexcept { return bars_.size(); }
  void clear() noexcept { bars_.clear(); }
  void notifyUpdated(std::string_view id, std::uint8_t op) const;
  void setObservers(const WorldObservers *observers) noexcept {
    observers_ = observers;
  }
  void addObservers(const WorldObservers *observers);
  void removeObservers(const WorldObservers *observers);

  static BossBarManager &forWorld(const World &world);
  /// 将 `secondary` 维度共享绑定到 `primary` 维度所属的同一个服务器级 `BossBarManager`。
  static void shareWithPrimary(const World &secondary, const World &primary);
  static void clearWorld(const World &world);

private:
  void notifyObserver(const CustomBossBar &bar, std::uint8_t op) const;

  std::map<std::string, CustomBossBar, std::less<>> bars_;
  std::uint64_t nextUuidCounter_ = 1;
  const WorldObservers *observers_ = nullptr;
  std::vector<const WorldObservers *> linkedObservers_;
};

std::optional<BossBarColor> parseBossBarColor(std::string_view name);
std::string_view bossBarColorName(BossBarColor color);

std::optional<BossBarOverlay> parseBossBarOverlay(std::string_view name);
std::string_view bossBarOverlayName(BossBarOverlay overlay);

} // namespace tuff
