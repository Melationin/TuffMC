#pragma once
// 世界级只读观测钩子与托管调度谓词（`WorldObservers`）：
// 从 `World` 头文件解耦所有 `std::function` 回调，减少头文件体积并消除 128 个 TU 对
// `std::function` 实例化与完整观测目标类型头文件的依赖。
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/tickets.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace tuff {

struct BlockEntity;
struct CustomBossBar;
class Entity;
struct DamageSource;
struct EntitySoundBroadcast;
enum class GameEventId : std::uint8_t;
struct GameEventContext;
struct LevelEventBroadcast;
struct LightChunkSnapshot;
struct ParticleBroadcast;
struct SoundBroadcast;
struct SystemChatBroadcast;
struct TitleBroadcast;
class World;
class WorldBorder;
struct Vec3;

struct WorldObservers {
  // Installed only while ServerWorldSet ticks this dimension.
  std::function<void(Entity &, Pos, PortalKind)> transferFallingBlockNow;
  using EntityLookup = std::function<std::shared_ptr<Entity>(
      const std::array<std::int32_t, 4> &)>;
  EntityLookup findEntityInOtherDimensions;
  // Unlike the entity index, a session can retain a dead player until respawn.
  EntityLookup findConnectedPlayer;
  std::function<bool(Entity &, const Vec3 &)> transferPearlOwner;

  std::function<void(World &)> blockEntityTicker;
  // 位于 `Level.sendBlockUpdated` / `doBlockEvent` 处的只读观测钩子（供网络广播使用）。
  // 消费方严禁在这些回调内部反向修改模拟状态。
  std::function<void(Pos, const BlockState &, int)> blockUpdateObserver;
  // `FallingBlockEntity` 在成功落地并放置方块后、销毁自身之前向追踪者发送的即时位置/状态修正通知。
  std::function<void(int, Pos, const BlockState &)> fallingBlockLandObserver;
  std::function<void(const BlockEvent &)> blockEventObserver;
  std::function<void(GameEventId, Vec3, const GameEventContext &)>
      gameEventObserver;
  // 在完整光照批次发布到主线程之后、且 `ChunkHolder.broadcastChanges` 排空普通方块更新之前执行。
  std::function<void(std::shared_ptr<const LightChunkSnapshot>)>
      lightPublicationObserver;
  // 显式 `World` 加载/卸载通知（独立于玩家会话视距追踪边界），在光照服务接受生命周期变更后于主线程触发。
  std::function<void(int, int, bool)> lightChunkLifecycleObserver;
  std::function<void()> blockUpdatesBroadcastObserver;
  std::function<void()> entityTrackingBroadcastObserver;
  std::function<void(const Entity &)> entityAddedObserver;
  std::function<void(int)> entityRemovedObserver;
  std::function<void(int collectorId, int targetId, int amount)>
      entityTakenObserver;
  std::function<void(int entityId, std::uint8_t eventId)> entityEventObserver;
  std::function<void(int entityId, std::uint8_t eventId)>
      entityEventTrackingOnlyObserver;
  std::function<void(int entityId, std::uint8_t eventId)>
      entityEventSelfOnlyObserver;
  std::function<void(int entityId, float hurtDir)> hurtAnimationObserver;
  std::function<void(int entityId, std::uint8_t action)> entityAnimateObserver;
  std::function<void(int breakerEntityId, Pos pos, int progress)>
      blockDestructionObserver;
  std::function<void()> nightSkippedObserver;
  std::function<void(std::uint8_t event, float param, bool dimensionOnly)>
      weatherEventObserver;
  std::function<void(Vec3, float, int)> explosionObserver;
  std::function<void(const LevelEventBroadcast &)> levelEventObserver;
  std::function<void(const SoundBroadcast &)> soundObserver;
  std::function<void(const EntitySoundBroadcast &)> soundEntityObserver;
  std::function<void(const ParticleBroadcast &)> particleObserver;
  std::function<void(Pos, BlockState, bool isFluid)>
      unsupportedRandomTickObserver;
  // 可选安装的 `WorldChunkManager` 脏标钩子：每次实际改变状态的写入（含嵌套 `setBlock`）都会汇报前后状态。
  std::function<void(Pos, const BlockState &, const BlockState &)>
      managedBlockMutationObserver;
  // 计划刻的调度、恢复、执行或移除时触发，汇报受影响的方块位置以便标脏。
  std::function<void(Pos)> tickMutationObserver;
  // 移动活塞推进、创建或移除时失效所属区块的持久化方块实体视图。
  std::function<void(Pos)> pistonEntityMutationObserver;
  // 任意方块实体（容器、比较器、未知实体等）创建、修改或移除时通知管理器标脏。
  std::function<void(Pos)> blockEntityMutationObserver;
  // 方块实体客户端同步更新通知钩子（对应 `ServerLevel.sendBlockUpdated` / `BlockEntity.getUpdatePacket` 广播）。
  std::function<void(const BlockEntity &)> blockEntitySyncObserver;
  // 运行时实体刻/增删观测器：由 `WorldChunkManager` 基于实体内置的持久化区块坐标
  // 实现 O(1) 源/目标区块标脏，无需全局 UUID 哈希表。
  std::function<void(Entity &, Vec3, bool)>
      managedEntityMutationObserver;
  // 可选安装的 `TicketType::EnderPearl` 钩子，由 `WorldChunkManager` 注入以在珍珠落点区块续期加载票。
  std::function<std::int64_t(int chunkX, int chunkZ)> enderPearlTicketObserver;
  // 钩子为空时保持旧版离线测试行为；在线模式下由 `WorldChunkManager` 安装基于票据缓存的位置就绪谓词。
  std::function<bool(Pos)> blockTickPositionReady;
  // 对应 `ServerLevel.shouldTickBlocksAt` -> `DistanceManager.inBlockTickingRange`：
  // 仅判定区块模拟等级 `<= BlockTickingLevel (32)`，不等待实体数据或周围邻块环，供 `World::runEvents` 使用。
  std::function<bool(Pos)> blockEventPositionReady;
  std::function<bool(Pos)> entityTickPositionReady;
  // 对应 `ChunkMap.forEachBlockTickingChunk`（`ChunkMap.java:945-955`）、
  // `ChunkMap.prepareTickingChunk`（`ChunkMap.java:674-688`）与
  // `DistanceManager.forEachEntityTickingChunk`（`DistanceManager.java:177-185`）：
  // 随机刻、降水与雷击仅要求模拟等级 <= EntityTickingLevel (31) 且
  // 区块 ticking future 就绪（loadingLevel <= BlockTickingLevel (32) 且 1 格邻居全为 FULL），
  // 不等待 entityDataReady 或 2 格邻居环。
  std::function<bool(Pos)> randomTickPositionReady;
  // 可选测试/观测钩子：在移动活塞实体完成推进并被移除后触发。
  std::function<void(World &, Pos)> pistonCompletionObserver;
  std::function<void(int, int)> managedLightPublishedObserver;
  std::function<void(const TitleBroadcast &)> titleObserver;
  std::function<void(const SystemChatBroadcast &)> systemChatObserver;
  std::function<int(World &, std::string_view id, bool isTag)> functionExecutor;
  // 龙战竞技场票据（对应 EnderDragonFight.java:184,222 TicketType.DRAGON 半径 9）。
  std::function<void(bool active, ChunkTicketPos center, int radius)>
      dragonTicketObserver;
  // 世界边界配置变更通知（由 WorldBorder setter 在挂载后触发）。
  std::function<void(const WorldBorder &)> worldBorderObserver;
  // 计分板实况变更通知（objective / display_slot / score / team）。
  std::function<void(std::string_view kind, std::string_view name)>
      scoreboardObserver;
  // BossBar 生命周期与进度/属性变更通知（op 对应 BossEventOperation 0..5）。
  std::function<void(const CustomBossBar &, std::uint8_t op)> bossBarObserver;
  // 实体拴绳挂接/解除通知（holderId == 0 表示解除）。
  std::function<void(int leasheeId, int holderId)> entityLeashObserver;
  // 实体受击伤害事件通知（对应 ClientboundDamageEventPacket 载荷）。
  std::function<void(int entityId, const DamageSource &source)> damageEventObserver;
  // 对应 ServerChunkCache.hasActiveTickets()：存在 KeepDimensionActive 票据时返回 true。
  std::function<bool()> hasActiveTickets;
  // 对应 ServerLevel.areEntitiesLoaded(ChunkPos.asLong(cx, cz))：中心 3x3 实体数据就绪判定。
  std::function<bool(int chunkX, int chunkZ)> chunkEntitiesLoaded;
  // 对应 CriteriaTriggers.SUMMONED_ENTITY（如末影龙复活对附近参与玩家派发）。
  std::function<void(const std::array<std::int32_t, 4> &playerUuid,
                     std::string_view entityTypeId)>
      summonedEntityObserver;
  // 对应 CriteriaTriggers.CURED_ZOMBIE_VILLAGER（僵尸村民治愈完成时向治愈玩家派发）。
  std::function<void(const std::array<std::int32_t, 4> &playerUuid,
                     std::string_view zombieTypeId,
                     std::string_view villagerTypeId)>
      curedZombieVillagerObserver;
};

} // namespace tuff
