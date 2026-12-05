#pragma once
/// @file protocol_sync.hpp
/// @brief 协议 775（Minecraft 26.1）客户端同步下行数据包线格式编码器。
///
/// 所有包 ID 均通过 `ProtocolData::packet("play", "clientbound", ...)` 从
/// `assets/protocol775/packet_ids.tsv` 动态查询，绝不硬编码猜测包 ID。
/// 线格式严格对照 Java 26.1 `Clientbound*Packet` 源码实现。

#include "tuff/core/nbt.hpp"
#include "tuff/network/session.hpp"
#include "tuff/network/wire.hpp"
#include "tuff/world/entity/attributes.hpp"
#include "tuff/world/scores/boss_bar.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {
class LivingEntity;
class WorldBorder;
} // namespace tuff

namespace tuff::net {

// ---------------------------------------------------------------------------
// 1. Attribute Sync (`minecraft:update_attributes`)
// ---------------------------------------------------------------------------

/// 查询 `AttributeId` 在 26.1 `BuiltInRegistries.ATTRIBUTE` 中的数值 ID（0..34）。
std::optional<int> attributeRegistryId(AttributeId id) noexcept;

/// 按名称（兼容带/不带 `minecraft:` 前缀）查询 26.1 `BuiltInRegistries.ATTRIBUTE` ID（0..34）。
std::optional<int> attributeRegistryIdByName(std::string_view name) noexcept;

/// 判断给定 `AttributeId` 在 26.1 协议中是否同步到客户端（含 `Gravity` 等客户端同步属性）。
bool isProtocolSyncableAttribute(AttributeId id) noexcept;

struct AttributeSnapshotEntry {
  int registryId = 0;
  double baseValue = 0.0;
  std::vector<AttributeModifier> modifiers;
};

/// 编码已封帧的 `minecraft:update_attributes` 数据包。
Bytes encodeUpdateAttributes(int entityId,
                             std::span<const AttributeSnapshotEntry> entries,
                             const ProtocolData &protocol);

/// 编码 `LivingEntity` 上全部可网络同步属性（`MaxHealth`, `MovementSpeed`, `AttackSpeed`,
/// `Scale`, `StepHeight`, `Gravity`, `BlockInteractionRange`, `Armor`, `ArmorToughness`,
/// `JumpStrength` 等）的 `minecraft:update_attributes` 封帧包。
Bytes encodeLivingAttributes(const LivingEntity &entity,
                             const ProtocolData &protocol);

/// 编码 `LivingEntity` 上 `isSyncDirty()` 的可同步属性并清除脏标志；若无脏属性返回 `std::nullopt`。
std::optional<Bytes> encodeDirtyLivingAttributes(LivingEntity &entity,
                                                 const ProtocolData &protocol);

/// 编码 `LivingEntity` 上 `isSyncDirty()` 的可同步属性快照（不清除脏标志），供只读广播使用。
std::optional<Bytes>
encodeDirtyLivingAttributesSnapshot(const LivingEntity &entity,
                                    const ProtocolData &protocol);

// ---------------------------------------------------------------------------
// 2. Scoreboard & Teams Sync
// ---------------------------------------------------------------------------

enum class ObjectivePacketMethod : std::uint8_t {
  Add = 0,
  Remove = 1,
  Update = 2,
};

enum class TeamPacketMethod : std::uint8_t {
  Add = 0,
  Remove = 1,
  Update = 2,
  AddEntities = 3,
  RemoveEntities = 4,
};

Bytes encodeSetDisplayObjective(DisplaySlot slot,
                                std::string_view objectiveName,
                                const ProtocolData &protocol);

Bytes encodeSetObjective(const Objective &objective,
                         ObjectivePacketMethod method,
                         const ProtocolData &protocol);

Bytes encodeSetPlayerTeamCreateOrUpdate(const PlayerTeam &team, bool create,
                                        const ProtocolData &protocol);

Bytes encodeSetPlayerTeamRemove(std::string_view teamName,
                                const ProtocolData &protocol);

Bytes encodeSetPlayerTeamMembership(std::string_view teamName,
                                    std::span<const std::string> entities,
                                    bool add, const ProtocolData &protocol);

Bytes encodeSetScore(std::string_view owner, std::string_view objectiveName,
                     const Score &score, const ProtocolData &protocol);

Bytes encodeResetScore(std::string_view owner,
                       std::optional<std::string_view> objectiveName,
                       const ProtocolData &protocol);

/// 对应 26.1 `PlayerList.updateEntireScoreboard` + `ServerScoreboard.getStartTrackingPackets`：
/// 先为所有队伍发送 `set_player_team` (method=0)，再按 `DisplaySlot` 去重同步已展示计分项及其分数。
std::vector<Bytes> encodeFullScoreboardSync(const Scoreboard &scoreboard,
                                            const ProtocolData &protocol);

// ---------------------------------------------------------------------------
// 3. WorldBorder Sync
// ---------------------------------------------------------------------------

Bytes encodeInitializeBorder(const WorldBorder &border,
                             const ProtocolData &protocol);

Bytes encodeSetBorderCenter(double centerX, double centerZ,
                            const ProtocolData &protocol);

Bytes encodeSetBorderLerpSize(double oldSize, double newSize,
                              std::int64_t lerpTime,
                              const ProtocolData &protocol);

Bytes encodeSetBorderSize(double size, const ProtocolData &protocol);

Bytes encodeSetBorderWarningDelay(int warningDelaySeconds,
                                  const ProtocolData &protocol);

Bytes encodeSetBorderWarningDistance(int warningBlocks,
                                     const ProtocolData &protocol);

// ---------------------------------------------------------------------------
// 4. BossBar (`minecraft:boss_event`)
// ---------------------------------------------------------------------------

enum class BossEventOperation : std::uint8_t {
  Add = 0,
  Remove = 1,
  UpdateProgress = 2,
  UpdateName = 3,
  UpdateStyle = 4,
  UpdateProperties = 5,
};

Bytes encodeBossEventAdd(const Uuid &id, const nbt::Tag &nameComponent,
                         float progress, BossBarColor color,
                         BossBarOverlay overlay, bool darkenScreen,
                         bool playMusic, bool createWorldFog,
                         const ProtocolData &protocol);

Bytes encodeBossEventAdd(const CustomBossBar &bar,
                         const ProtocolData &protocol);

Bytes encodeBossEventRemove(const Uuid &id, const ProtocolData &protocol);

Bytes encodeBossEventUpdateProgress(const Uuid &id, float progress,
                                    const ProtocolData &protocol);

Bytes encodeBossEventUpdateName(const Uuid &id, const nbt::Tag &nameComponent,
                                const ProtocolData &protocol);

Bytes encodeBossEventUpdateStyle(const Uuid &id, BossBarColor color,
                                 BossBarOverlay overlay,
                                 const ProtocolData &protocol);

Bytes encodeBossEventUpdateProperties(const Uuid &id, bool darkenScreen,
                                      bool playMusic, bool createWorldFog,
                                      const ProtocolData &protocol);

// ---------------------------------------------------------------------------
// 5. Combat / Leash / UI / Admin Sync
// ---------------------------------------------------------------------------

/// 查询 26.1 `minecraft:damage_type` 注册表数值 ID（来自 `registry_ids.tsv`）。
std::optional<int> damageTypeRegistryId(std::string_view damageTypeId) noexcept;

Bytes encodeDamageEventById(int entityId, int damageTypeId, int sourceCauseId,
                            int sourceDirectId,
                            std::optional<Vec3> sourcePosition,
                            const ProtocolData &protocol);

Bytes encodeDamageEvent(int entityId, std::string_view damageTypeId,
                        int sourceCauseId, int sourceDirectId,
                        std::optional<Vec3> sourcePosition,
                        const ProtocolData &protocol);

Bytes encodeSetEntityLink(int sourceEntityId, int destEntityId,
                          const ProtocolData &protocol);

Bytes encodeStopSound(std::optional<SoundSource> source,
                      std::optional<std::string_view> soundId,
                      const ProtocolData &protocol);

Bytes encodeTabList(const nbt::Tag &headerComponent,
                    const nbt::Tag &footerComponent,
                    const ProtocolData &protocol);

Bytes encodeTabListText(std::string_view headerText,
                        std::string_view footerText,
                        const ProtocolData &protocol);

Bytes encodeSetSimulationDistance(int simulationDistance,
                                  const ProtocolData &protocol);

Bytes encodeServerData(const nbt::Tag &motdComponent,
                       std::optional<std::span<const std::uint8_t>> iconBytes,
                       const ProtocolData &protocol);

Bytes encodeServerDataText(
    std::string_view motdText,
    std::optional<std::span<const std::uint8_t>> iconBytes,
    const ProtocolData &protocol);

} // namespace tuff::net
