#pragma once
/// @file player_data_storage.hpp
/// @brief 原版 26.1 玩家档案持久化（`<worldDir>/players/data/<uuid-dashed>.dat` 原子 gzip NBT 读写）。
///
/// 源码对照：`net/minecraft/world/level/storage/PlayerDataStorage.java`、`ServerPlayer.java`、`Player.java`。
/// 本头文件位于 `tuff_core`，严禁引入任何 `tuff/network/*` 头文件。

#include "tuff/core/nbt.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/storage/world_layout.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace tuff {

/// 玩家加载结果摘要（包含需要由世界/会话层应用的维度及强制重生标记）。
struct LoadedPlayerData {
  std::string dimension = "minecraft:overworld";
  int gameMode = 0;
  std::optional<int> previousGameMode;
  bool respawnForced = false;
  std::optional<nbt::Tag> recipeBook;
  nbt::RootTag rawDocument;
};

/// 对齐 26.1 `PlayerDataStorage`：负责 `<worldDir>/players/data/<uuid-dashed>.dat`
/// 的原子 gzip NBT 读写（写 `.dat.tmp.*` + 保留 `.dat_old` 备份 + 重命名替换），
/// 并在主文件损坏时回退读取 `.dat_old`。
class PlayerDataStorage {
public:
  PlayerDataStorage() = default;
  explicit PlayerDataStorage(std::filesystem::path worldDir);

  void setWorldDirectory(std::filesystem::path worldDir) {
    worldDir_ = std::move(worldDir);
  }
  const std::filesystem::path &worldDirectory() const noexcept {
    return worldDir_;
  }
  std::filesystem::path playerDataDirectory() const {
    return storage::WorldLayout(worldDir_).playerDataDir();
  }
  std::filesystem::path playerFilePath(std::string_view dashedUuid) const;
  std::filesystem::path playerOldFilePath(std::string_view dashedUuid) const;

  /// 将 `player` 当前完整状态序列化为 26.1 玩家 NBT 根文档（含 `DataVersion: 4786`）。
  static nbt::RootTag encodePlayer(
      const ServerPlayer &player,
      std::string_view dimensionId = "minecraft:overworld",
      bool respawnForced = false,
      const nbt::RootTag *existingDocument = nullptr,
      const nbt::Tag *recipeBookTag = nullptr);

  /// 将 NBT 根文档恢复到 `player`（含位置、速度、朝向、模式、生命/饥饿/经验、背包/末影箱、效果、重生点等）。
  static LoadedPlayerData decodePlayer(ServerPlayer &player,
                                       const nbt::RootTag &root);

  /// 原子保存 `player` 档案到 `<worldDir>/players/data/<uuid>.dat`（自动保留 `.dat_old`）。
  void save(const ServerPlayer &player,
            std::string_view dimensionId = "minecraft:overworld",
            bool respawnForced = false,
            const nbt::RootTag *existingDocument = nullptr,
            const nbt::Tag *recipeBookTag = nullptr) const;
  void save(std::string_view dashedUuid, const ServerPlayer &player,
            std::string_view dimensionId = "minecraft:overworld",
            bool respawnForced = false,
            const nbt::RootTag *existingDocument = nullptr,
            const nbt::Tag *recipeBookTag = nullptr) const;

  /// 从 `<worldDir>/players/data/<uuid>.dat`（损坏时回退 `.dat_old`）加载玩家档案并填充 `player`。
  /// 档案不存在时返回 `std::nullopt`（不修改 `player`）。
  std::optional<LoadedPlayerData> load(std::string_view dashedUuid,
                                       ServerPlayer &player) const;
  std::optional<LoadedPlayerData> load(ServerPlayer &player) const;

  /// 仅读取并升级玩家 NBT 文档而不绑定到实体；不存在返回 `std::nullopt`。
  std::optional<nbt::RootTag> readRaw(std::string_view dashedUuid) const;

  /// 将 `ServerPlayer::uuid`（4 个大端 int32）格式化为标准小写连字符 UUID。
  static std::string formatUuid(const std::array<std::int32_t, 4> &words);

private:
  std::filesystem::path worldDir_;
};

} // namespace tuff
