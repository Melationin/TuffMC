#pragma once
// 核心世界模拟引擎（`World`）与实体区段空间索引桶（`EntitySectionBucket`）。
// 承载调色板压缩区段存储、按原版 26.1 顺序分离派发的更新链（形状更新、邻居通知、方块/流体计划刻、
// 方块事件、活塞与容器方块实体、随机刻）、实体空间查询与按轴滑移碰撞/单遍推挤，以及光照和托管生命周期观测钩子。
#include "tuff/world/level/chunk_map.hpp"
#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/level/map_data.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/entity/player_spatial_grid.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/core/tag_registry.hpp"
#include "tuff/world/level/weather.hpp"
#include "tuff/world/level/world_game_rules.hpp"
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <type_traits>
#include <vector>

namespace tuff {

struct BlockEntityTickManager;
struct DamageSource;
struct DataPackState;
class Entity;
struct WorldEntitySpatialTraits;
template <class E, class Traits> struct EntitySectionBucketOf;
template <class E, class Traits> class EntitySectionStorageOf;
using EntitySectionBucket =
    EntitySectionBucketOf<Entity, WorldEntitySpatialTraits>;
using EntitySectionStorage =
    EntitySectionStorageOf<Entity, WorldEntitySpatialTraits>;
enum class EntitySectionFlag : std::uint8_t;
class EntitySectionManager;
struct ExplosionWorkspace;
class GameEventDispatcher;
enum class GameEventId : std::uint8_t;
struct GameEventContext;
struct LightChunkInput;
class LivingEntity;
class LootTableRegistry;
class CollectingNeighborUpdater;
class PeriodicCleanupManager;
class RecipeRegistry;
class Raid;
class Raids;
class EndDragonFight;
class RandomSequences;
struct TriggerStore;
class WorldBorder;
class Scoreboard;
struct WorldDiagnostics;
struct WorldObservers;

enum class TitleAction : std::uint8_t {
  Clear = 0,
  Reset = 1,
  Title = 2,
  Subtitle = 3,
  ActionBar = 4,
  Times = 5,
};

struct TitleBroadcast {
  int targetEntityId = -1;
  TitleAction action = TitleAction::Clear;
  nbt::Tag component;
  int fadeIn = -1;
  int stay = -1;
  int fadeOut = -1;
};

struct SystemChatBroadcast {
  int targetEntityId = -1;
  nbt::Tag component;
  bool overlay = false;
};

struct ScheduledFunction {
  std::string id;
  std::int64_t triggerTime = 0;
  std::uint64_t sequentialId = 0;
  bool isTag = false;
  std::string callbackId;
};

// 对应 26.1 `TimerQueue<MinecraftServer>`（`TimerQueue.java:22-116`）：
// 服务端全局共享的 `/schedule` 事件队列，持久化至 `data/minecraft/scheduled_events.dat`，
// 仅在主世界（Overworld）推进 `gameTime` 时每刻排空一次。
struct ScheduledFunctionQueue {
  std::vector<ScheduledFunction> events;
  std::uint64_t nextSequentialId = 1;
  bool dirty = false;

  void schedule(std::string id, std::int64_t triggerTime, bool isTag,
                bool replace, std::string callbackId = {});
  int clear(std::string_view id);
  void load(std::vector<ScheduledFunction> loaded);
};

struct AdvancementDefinition {
  std::string id;
  std::optional<std::string> parent;
  std::vector<std::string> criteria;
};

// 26.1 方块掉落求值选项（对应 `BlockBehaviour.getDrops` 的 `LootParams` 构建参数）。
struct BlockLootOptions {
  const ItemStack *tool = nullptr;
  Entity *breaker = nullptr;
  const BlockEntity *blockEntity = nullptr;
  std::optional<float> explosionRadius;
  bool checkGameRule = true;
};

// 对应 26.1 `Level.ExplosionInteraction`。
enum class ExplosionInteraction : std::uint8_t {
  None,
  Block,
  Mob,
  Tnt,
  Trigger,
};

struct ExplosionHitPlayer {
  int entityId = 0;
  Vec3 knockback{};
};

struct ExplosionResult {
  int blockCount = 0;
  std::vector<ExplosionHitPlayer> hitPlayers;
};

// 结构方块保存到内存的结构模板（对应 StructureTemplate 的最小子集）。
// 目前只保存方块状态；实体与 generated/<ns>/structures/<path>.nbt 磁盘持久化仍是
// TODO（见 StructureBlockEntity::saveStructure 实现处）。
struct SavedStructureBlock {
  Pos pos{};
  BlockState state{};
};

struct SavedStructureTemplate {
  Pos size{};
  std::vector<SavedStructureBlock> blocks;
  std::string author;
};

class World;

// 命令方块单次执行的输出（对应 `BaseCommandBlock.performCommand` 里
// `CommandSourceStack.withCallback` 的成功计数与 `CloseableCommandBlockSource` 的 lastOutput）。
struct CommandBlockExecution {
  int successCount = 0;
  bool hasLastOutput = false;
  // 对应 `Component.literal(...)`；网络层/调度器负责把纯文本转成组件。
  std::string lastOutput;
};

// 命令方块执行钩子：对应 `ServerLevel.getServer().getCommands().performPrefixedCommand`。
// `tuff_core` 不能依赖 `tuff/network/*`，因此由服务端或测试注入具体调度器。
// 返回 false 表示本世界没有安装执行器（命令视为未执行，successCount 保持 0）。
using CommandBlockExecutorFn =
    bool (*)(World &world, Vec3 position, float yaw, std::string_view command,
             int permissionLevel, CommandBlockExecution &out);

// 对应 26.1 `Biome.Precipitation`。
enum class Precipitation : std::uint8_t { None = 0, Rain = 1, Snow = 2 };

namespace worldgen {
class ChunkGenerator;
class WorldgenRegistries;
struct CustomSpawnerSet;
// S-4 运行期刷怪的跨刻复用容器（定义在 worldgen/natural_spawner.hpp）。
struct NaturalSpawnScratch;
struct SpawningChunkCandidate;
} // namespace worldgen

// 单维度世界模拟核心（对应原版 `ServerLevel` / `Level`）：
// 管理已加载区块、方块读写与各类原版更新链、计划刻、方块事件、方块实体与实体物理。
class World {
public:
  explicit World(int minY = -64, int maxY = 320,
                 int maxNeighborUpdates = 1000000);
  explicit World(DimensionTypeSpec dimension, int maxNeighborUpdates = 1000000,
                 std::string_view dimensionId = {});
  ~World();
  World(World &&) noexcept;
  World &operator=(World &&) noexcept;
  std::weak_ptr<const bool> aliveToken() const noexcept { return aliveToken_; }
  World(const World &) = delete;
  World &operator=(const World &) = delete;
  ChunkMap &chunkMap() noexcept { return *chunkMap_; }
  const ChunkMap &chunkMap() const noexcept { return *chunkMap_; }

  // 对应原版 StructureTemplateManager 的内存模板表。结构方块 SAVE/LOAD 共用。
  std::map<std::string, SavedStructureTemplate, std::less<>>
      savedStructureTemplates;

  // ~registerLight=false~ 只建立区块节点、不向光照引擎提交登记，用于“生成后再
  // 统一登记”的晋升路径（此时方块还没导入，提交进去的会是空几何）。
  void loadChunk(int x, int z, bool registerLight = true);
  // 从 `ProtoChunk` 就地/零拷贝晋升安装为运行态 `WorldChunk`，同步后处理流体刻与 POI。
  bool installGeneratedProtoChunk(std::shared_ptr<worldgen::ProtoChunk> protoPtr);
  void unloadChunk(int x, int z);
  bool isChunkLoaded(int x, int z) const;
  // 测试可见：区块当前在 `LightService` 中登记的单调光照生命周期代次。
  std::uint64_t chunkLightEpochForTest(int x, int z) const;
  // 测试可见：光照请求序号。
  std::uint64_t chunkRequiredLightGenerationForTest(int x, int z) const;
  bool isLoaded(Pos pos) const;
  bool isLoaded(Pos pos, const WorldChunk *&outChunk) const;
  bool isLoaded(Pos pos, WorldChunk *&outChunk);
  // 显式有序的数据包列表，按优先级从低到高排列。仅在全部新定义构建完成后才原子替换当前世界的标签快照。
  TagReloadResult reloadTags(const std::vector<std::filesystem::path> &packs);
  BlockTagRegistry::ReloadResult reloadBlockTags(const std::vector<std::filesystem::path> &packs);
  const WorldTagBundle &tagBundle() const noexcept;
  std::shared_ptr<const WorldTagBundle> tagBundlePtr() const noexcept;

  bool hasTag(const BlockState &state, BlockTag tag) const noexcept;
  bool hasTag(const Block &block, BlockTag tag) const noexcept;
  bool hasTag(const Item &item, ItemTag tag) const noexcept;
  bool hasTag(EntityTypeId id, EntityTypeTag tag) const noexcept;
  bool hasTag(std::string_view entityType, EntityTypeTag tag) const noexcept;
  bool hasTag(std::string_view biomeId, BiomeTag tag) const noexcept;
  bool hasTag(std::string_view structureId, StructureTag tag) const noexcept;

  std::optional<bool> hasBlockTag(const BlockState &state, std::string_view tag) const;
  std::optional<bool> hasItemTag(const Item &item, std::string_view tag) const;
  std::optional<bool> hasItemTag(std::string_view itemId, std::string_view tag) const;
  std::optional<bool> hasEntityTypeTag(std::string_view entityType, std::string_view tag) const;
  std::optional<bool> hasBiomeTag(std::string_view biomeId, std::string_view tag) const;
  std::optional<bool> hasStructureTag(std::string_view structureId, std::string_view tag) const;

  const BlockTagRegistry *customBlockTags() const { return blockTags_.get(); }
  bool hasCustomBlockTags() const noexcept { return blockTags_ != nullptr; }
  std::uint64_t blockTagRevision() const { return blockTagRevision_; }
  bool anyClimbableBlockPossible() const noexcept {
    return anyClimbableBlockPossible_;
  }
  std::uint64_t climbableBlockRevision() const noexcept {
    return climbableBlockRevision_;
  }

  // 26.1 战利品表注册表与命名随机序列（LT-1）：
  // 默认自动接入全量 1,326 张 `assets/loot26_1/` 战利品表，支持 `--data-pack` 叠加覆盖。
  const LootTableRegistry &lootTables() const;
  void setLootTables(std::shared_ptr<const LootTableRegistry> registry);
  bool reloadLootTables(const std::vector<std::filesystem::path> &packs,
                        std::vector<std::string> *outErrors = nullptr);
  const RecipeRegistry &recipes() const;
  void setRecipes(std::shared_ptr<const RecipeRegistry> registry);
  RandomSequences &randomSequences() noexcept { return *randomSequences_; }
  const RandomSequences &randomSequences() const noexcept {
    return *randomSequences_;
  }
  void setRandomSequences(std::shared_ptr<RandomSequences> sequences);
  void setRandomSequenceSeedOverride(
      std::optional<std::int64_t> seedOverride) noexcept {
    randomSequenceSeedOverride_ = seedOverride;
  }
  std::int64_t randomSequenceSeed() const noexcept {
    return randomSequenceSeedOverride_.value_or(
        static_cast<std::int64_t>(seed));
  }
  // 可选启用的后台光照接管（L-1）。当前生产服务端默认关闭；尚未实现完整光照传播与协议级光照快照。
  void enableLighting(LightWorkerOptions options = {});
  void disableLighting();

  bool lightingEnabled() const { return lightService_ != nullptr; }
  LightService *lightService() const { return lightService_.get(); }
  // 线程安全获取当前光照服务共享所有权，供后台世界生成线程在 `disableLighting()` / 析构并发窗口内安全调用。
  std::shared_ptr<LightService> lightServiceShared() const {
    std::lock_guard<std::mutex> lock(lightServiceMutex_);
    return lightService_;
  }
  void setCleanupManager(std::shared_ptr<PeriodicCleanupManager> manager,
                         bool autoAdvance = true);
  // 分批压缩近期被写入过的方块区段（回收失效调色盘槽位并降位宽/折叠单值区段），返回本次检查并压缩的区段数。
  std::size_t compactDirtyBlockSections(std::size_t maxSections = 16);
  const std::shared_ptr<PeriodicCleanupManager> &cleanupManager() const noexcept;
  // 主线程光照结果移交入口。在世界刻冻结时也可合法调用，使已完成的光照批次能立即同步至玩家会话。
  void drainLightPublications();
  // 查询期按原版语义动态合成亮度：方块光与天空光在存储上保持分离，
  // 本接口读取主线程双层缓存并返回 `max(block, sky - skyDarken)`，无需额外分配合成区段。
  int getBrightness(Pos pos, int skyDarken = 0) const;
  BlockState getBlock(Pos pos) const;
  std::optional<BlockState> getBlockIfLoaded(Pos pos) const;
  // 对应 `Heightmap.Types` 的四张终态高度图。导入区块或原始批量写入后统一初始化，
  // 常规 `setBlock` 严格按 `LevelChunk.setBlockState` 的顺序同步更新它们。
  const Heightmap *heightmap(int chunkX, int chunkZ, HeightmapType type) const;
  int height(HeightmapType type, int blockX, int blockZ) const;
  void primeHeightmaps();
  // 只重建单个区块的四张终态高度图。逐区块导入/晋升时使用，避免对整个已加载
  // 世界做一次全量重扫（installProtoChunkIntoWorld 原先每个区块都会触发该全量扫描）。
  void primeHeightmaps(int chunkX, int chunkZ);
  // 在批量原始写入后，用当前权威区块状态替换已入队的导入前光照快照。未启用光照时为空操作。
  void refreshLightSnapshots();
  // 只把单个区块的几何/持久化光照重新投递给光照引擎。逐区块晋升时必须用它，
  // 不能用 refreshLightSnapshots()（后者会重投所有已加载区块，令 N 个区块的
  // 导入退化为 O(N^2) 次提交）。
  void reloadChunkLight(int x, int z);
  void setChunkPersistedLight(int x, int z, PersistedChunkLight persisted);
  // 生成路径零拷贝安装：把 ProtoChunk 的区段存储整体 move 进已加载区块
  // （位宽/调色板/计数器/随机刻分桶原样保留），并按新内容重建该区段的 POI。
  // 返回 false 表示区块未加载或区段超出高度。
  bool adoptSectionStorage(int x, int z, int sectionY, BlockSection &&section);
  // 按维度独立的兴趣点索引（对应原版 `PoiManager` / `PoiSection`）。
  PoiStorage &pois() { return *poiStorage_; }
  const PoiStorage &pois() const { return *poiStorage_; }
  // 导出单个区块调色板区段的只读拷贝快照（不暴露内部可变状态）。
  ChunkSnapshot snapshotChunk(int chunkX, int chunkZ) const;
  std::string_view getNoiseBiome(int quartX, int quartY, int quartZ) const;
  void setSectionBiomes(int chunkX, int sectionY, int chunkZ,
                        BiomePalettedContainer biomes);
  bool setBlock(Pos pos, BlockState state, int flags = 3, int limit = 512);
  // 对应 `Level.removeBlock`：写回该位置当前所属的流体遗留方块而非强制写空气，
  // 从而使含水宿主方块被破坏后能保留水体（`Level.java:276-280`）。`movedByPiston` 与原版一样设置标志位 64。
  bool removeBlock(Pos pos, bool movedByPiston = false);
  bool destroyBlock(Pos pos, bool dropResources, Entity *breaker = nullptr,
                    int updateLimit = 512);
  void rawSetBlock(Pos pos, BlockState state);
  // 将解码后的单个 16x16x16 区段直接批量导入已加载区块，避免逐格走 `setBlock` 开销。
  void importSectionBlocks(int cx, int cz, int sectionY,
                           std::span<const BlockState::Id> palette,
                           std::span<const std::uint16_t, kLightVolume> indices);
  std::map<Pos, BlockState> allBlocks() const;
  int minY() const { return minY_; }
  int maxY() const { return maxY_; }
  int sectionCount() const { return ((maxY_ - minY_) + 15) / 16; }
  const BlockSection *loadedSectionAt(Pos p) const;
  // 按区块坐标 (cx, cz) 一次性抓取 [sy0..sy1] 连续区段指针到 out（供 LocalSectionCache 使用）。
  void fillSectionColumn(int cx, int cz, int sy0, int sy1,
                         const BlockSection **out) const noexcept;
  const DimensionTypeSpec &dimension() const noexcept { return dimension_; }
  const std::string &dimensionId() const noexcept { return dimensionId_; }
  void setDimension(DimensionTypeSpec dimension,
                    std::string_view dimensionId = {});
  // `LevelChunkSection` 容量：24 * 16 = 384 格纵向跨度，覆盖默认 `-64..320` 维度。
  // 区块区段表采用该大小的固定内联数组以消除每区段指针跳转，因此构造函数会拒绝更高的世界。
  // 共享区段容量与随机刻微区段布局定义在 chunk_section.hpp，World 保留同名别名。
  static constexpr int kSectionCapacity = tuff::kSectionCapacity;
  static constexpr int kRandomTickMinisectionSize =
      tuff::kRandomTickMinisectionSize;
  static constexpr int kRandomTickMinisectionCount =
      tuff::kRandomTickMinisectionCount;
  // 对应 `ServerLevelMixin.MAX_COUNT_FOR_BLOCK_SEARCH_AFTER_RANDOM_CHANCE = 4096 * 0.09375`：
  // 低于该阈值走微区段稀疏直达路径，高于该阈值直接按随机索引探测。
  static constexpr int kRandomTickSparseThreshold = 384;
  std::optional<BlockState> coralPlacementState(Pos pos,
                                                const BlockState &selected,
                                                Direction clickedFace);
  // 分离的方块更新与形状更新入口（严禁合并成泛化邻居刷新以保持原版红石时序）：
  BlockState updateFromNeighbourShapes(Pos p, const BlockState &state);
  void updateOrDestroy(Pos p, const BlockState &oldState,
                       const BlockState &newState, int flags, int limit);
  void neighborShapeChanged(Pos p, Direction d, Pos neighbor,
                            const BlockState &state, int flags, int limit);
  void updateNeighbourShapes(Pos p, const BlockState &state, int flags,
                             int limit);
  void updateIndirectNeighbourShapes(Pos p, const BlockState &state, int flags,
                                     int limit);
  void affectNeighborsAfterRemoval(Pos p, const BlockState &state, bool moved);
  void neighborChanged(Pos pos, const BlockRef &source);
  void neighborChanged(const BlockState &state, Pos pos,
                       const BlockRef &source, bool movedByPiston = false);
  void updateNeighborsAt(Pos pos, const BlockRef &source,
                         std::optional<Direction> skip = {});
  void updateNeighborsAtExceptFromFacing(Pos pos, const BlockRef &source,
                                         Direction skip) {
    updateNeighborsAt(pos, source, skip);
  }
  void updateNeighbourForOutputSignal(Pos pos, const BlockRef &changedBlock);
  void scheduleTick(Pos pos, const BlockRef &block, int delay,
                    int priority = 0);
  // 对应 `LevelTicks.schedule`：插入已构造好的计划刻（用于存档恢复或测试夹具），
  // 与 `LevelChunkTicks.schedule` 一致按 `(pos, block)` 去重。
  bool scheduleTick(const ScheduledTick &tick);
  // 对应 `LevelChunkTicks.scheduleUnchecked`：完整保留存档列表中可能已存在的重复项。
  bool restoreScheduledTick(const ScheduledTick &tick);
  // 对应 `LevelChunkTicks(List<SavedTick>)` 构造函数：在解包前将尚未解包的存档刻键登记到去重集合。
  bool reservePendingBlockTick(Pos pos, const BlockRef &block);
  bool hasScheduledTick(Pos pos, const BlockRef &block) const;
  bool willTickThisTick(Pos pos, const BlockRef &block) const;
  std::size_t scheduledTickCount() const;
  // 按实际派发（drain）顺序返回确定性快照，供日志、调试工具与测试断言使用。
  std::vector<ScheduledTick> scheduledTicks() const;
  std::vector<PistonSnapshot> snapshotChunkPistons(int chunkX,
                                                    int chunkZ) const;
  std::vector<nbt::Tag> snapshotChunkBlockEntities(int chunkX,
                                                   int chunkZ) const;
  // 用于在线持久化的按区块计划刻访问接口：仅访问目标区块自身容器，避免遍历全维度队列。
  ChunkTickSnapshot snapshotChunkTicks(int chunkX, int chunkZ) const;
  ChunkTickSnapshot takeChunkTicks(int chunkX, int chunkZ);
  std::size_t chunkTickCount(int chunkX, int chunkZ) const;
  // 对应 `ServerLevel.fluidTicks`：独立的流体计划刻 `LevelTicks` 容器。
  // 与方块计划刻一样按 `(pos, fluid)` 去重，且两者绝不共享容器状态。
  bool scheduleFluidTick(Pos pos, const FluidRef &fluid, int delay,
                         int priority = 0);
  bool scheduleFluidTick(const ScheduledTick &tick, const FluidRef &fluid);
  // 对应 `LevelChunkTicks.scheduleUnchecked`，用于恢复存档中的流体计划刻列表。
  bool restoreFluidTick(const ScheduledTick &tick, const FluidRef &fluid);
  // 对应 `LevelChunkTicks(List<SavedTick>)` 构造函数：在解包前将尚未解包的流体存档刻键登记到去重集合。
  bool reservePendingFluidTick(Pos pos, const FluidRef &fluid);
  bool hasFluidTick(Pos pos, const FluidRef &fluid) const;
  std::size_t fluidTickCount() const;
  std::vector<std::pair<ScheduledTick, FluidRef>> fluidTicks() const;
  void blockEvent(Pos pos, const BlockRef &block, int type, int data);
  std::size_t blockEventCount() const;
  std::vector<BlockEvent> pendingBlockEvents() const;
  // Clears pending block ticks and queued block events inside [minPos, maxPos] inclusive
  // (matches ServerLevel.getBlockTicks().clearArea + clearBlockEvents in StructureUtils.clearSpaceForStructure).
  void clearBlockTicksAndEventsInBox(Pos minPos, Pos maxPos);
  GameEventDispatcher &gameEventDispatcher() noexcept {
    return *gameEventDispatcher_;
  }
  const GameEventDispatcher &gameEventDispatcher() const noexcept {
    return *gameEventDispatcher_;
  }
  void gameEvent(GameEventId event, Vec3 pos);
  void gameEvent(GameEventId event, Vec3 pos, const GameEventContext &ctx);
  void gameEvent(GameEventId event, Pos pos);
  void gameEvent(GameEventId event, Pos pos, const GameEventContext &ctx);
  // 26.1 世界级视觉与听觉广播（经 `WorldObservers` 解耦派发给协议层；无观测器时零开销）。
  void levelEvent(int type, Pos pos, int data = 0,
                  std::optional<int> excludeEntityId = std::nullopt);
  void levelEventBlockState(int type, Pos pos, const BlockState &state,
                            std::optional<int> excludeEntityId = std::nullopt);
  void globalLevelEvent(int type, Pos pos, int data = 0);
  void playSound(std::string_view soundId, SoundSource source, Vec3 pos,
                 float volume = 1.0f, float pitch = 1.0f,
                 std::optional<int> excludeEntityId = std::nullopt,
                 std::optional<float> fixedRange = std::nullopt);
  void playSound(std::string_view soundId, SoundSource source, Pos pos,
                 float volume = 1.0f, float pitch = 1.0f,
                 std::optional<int> excludeEntityId = std::nullopt);
  void playEntitySound(std::string_view soundId, SoundSource source,
                       const Entity &entity, float volume = 1.0f,
                       float pitch = 1.0f,
                       std::optional<int> excludeEntityId = std::nullopt,
                       std::optional<float> fixedRange = std::nullopt);
  void sendParticles(std::string_view particleId, Vec3 pos, int count,
                     Vec3 dist, float maxSpeed,
                     ParticlePayload payload = SimpleParticlePayload{},
                     bool overrideLimiter = false, bool alwaysShow = false,
                     std::optional<int> targetEntityId = std::nullopt);
  int getDirectSignal(Pos pos, Direction direction) const;
  int getDirectSignalTo(Pos pos) const;
  int getControlInputSignal(Pos pos, Direction direction, bool diodesOnly) const;
  int getSignal(Pos pos, Direction direction) const;
  int getBestNeighborSignal(Pos pos) const;
  bool hasSignal(Pos pos, Direction direction) const;
  bool hasNeighborSignal(Pos pos) const;
  bool wireShouldSignal() const { return wireShouldSignal_; }
  void setWireShouldSignal(bool value) const { wireShouldSignal_ = value; }
  int comparatorOutput(Pos pos) const;
  void setComparatorOutput(Pos pos, int value);
  int comparatorOutputSignal(Pos pos) const { return comparatorOutput(pos); }
  void setComparatorOutputSignal(Pos pos, int value) {
    setComparatorOutput(pos, value);
  }
  struct TorchToggle {
    Pos pos;
    std::int64_t when = 0;
  };
  std::deque<TorchToggle> &recentTorchToggles() { return recentTorchToggles_; }
  void tick(bool runsNormally = true);
  bool runsNormally() const noexcept { return runsNormally_; }
  std::int64_t gameTime() const { return time_; }
  void setGameTime(std::int64_t value) {
    time_ = value;
    lastInhabitedUpdate_ = value;
  }
  // 仅发布外部驱动（ServerWorldSet）推进后的 gameTime，不重置 lastInhabitedUpdate_，
  // 使各维度在主循环内仍能按正常时间差（+1）累计 chunk inhabitedTime。
  void publishGameTime(std::int64_t value) noexcept { time_ = value; }
  void setExternalGameTime(bool external) noexcept {
    externalGameTime_ = external;
  }
  bool hasExternalGameTime() const noexcept { return externalGameTime_; }
  using ClockTimeReader =
      std::function<std::optional<std::int64_t>(std::string_view clockId)>;
  void setClockTimeReader(ClockTimeReader reader) noexcept {
    clockTimeReader_ = std::move(reader);
  }
  bool hasBoundWorldClock() const noexcept {
    return static_cast<bool>(clockTimeReader_);
  }
  std::int64_t dayTime() const {
    if (clockTimeReader_) {
      if (!dimension_.defaultClock.empty()) {
        if (const auto ticks = clockTimeReader_(dimension_.defaultClock))
          return *ticks;
      }
      return 0;
    }
    return dayTime_.value_or(time_);
  }
  // 对应 26.1 `Level.getOverworldClockTime()`（`Level.java:893-895`）：
  // 区域难度在所有维度均读取共享的 `minecraft:overworld` 时钟，独立 World 下回退到 `dayTime()`。
  std::int64_t overworldClockTime() const {
    if (clockTimeReader_) {
      if (const auto ticks = clockTimeReader_("minecraft:overworld"))
        return *ticks;
      return 0;
    }
    return dayTime();
  }
  void setDayTime(std::int64_t value) {
    dayTime_ = value;
    syncSkyAndMoonFromTime(true);
  }
  void clearDayTimeOverride() noexcept { dayTime_.reset(); }
  std::int64_t chunkInhabitedTime(int chunkX, int chunkZ) const noexcept;
  void setChunkInhabitedTime(int chunkX, int chunkZ,
                             std::int64_t value) noexcept;
  bool isHandlingTick() const { return handlingTick_; }

  // 26.1 地图持久化数据注册表（对应 `ServerLevel.getFreeMapId` / `getMapData` / `setMapData`）。
  int allocateMapId(MapItemSavedData data);
  MapItemSavedData *getMapData(int mapId);
  const MapItemSavedData *getMapData(int mapId) const;
  void setMapData(int mapId, MapItemSavedData data);
  // 基准测试使用的轻量工作计数器：派发计数包含传给 `tickFluidAt` 的陈旧/空条目，
  // 写入计数统计从已派发流体刻内部成功发起的 `setBlock` 次数。
  std::uint64_t fluidDispatchCount() const { return fluidDispatches_; }
  std::uint64_t fluidWriteCount() const { return fluidWrites_; }
  std::vector<LogEntry> log;
  WorldObservers &observers() noexcept { return *observers_; }
  const WorldObservers &observers() const noexcept { return *observers_; }
  // 可选的 26.1 `MINECART_IMPROVEMENTS` 实验性矿车行为开关。
  bool minecartImprovements = false;
  // 当世界机制（如活塞、传送、水流等）在实体自身 tick 之外移动了实体时，立即同步更新其区段空间索引，
  // 并将原索引位置通知管理器，防止区段桶与持久化状态滞后到下一个实体刻才发现位置变化。
  void synchronizeEntityAfterMove(Entity &entity, Vec3 previousPosition);
  // 仅用于测试夹具：模拟两次 tick 之间的显式桶迁移，并用稳定的持久 UUID 触发生产跨边界观测回调。
  void moveEntityForManagedTest(const Entity &entity, Vec3 to);
  WorldDiagnostics &diagnostics() noexcept { return *diagnostics_; }
  const WorldDiagnostics &diagnostics() const noexcept { return *diagnostics_; }

  // 统一区块级 BlockEntity 读写与遍历接口（数据驻留于 WorldChunk::blockEntities）。
  std::shared_ptr<BlockEntity> getBlockEntity(Pos pos) const;
  template <class T> std::shared_ptr<T> getBlockEntity(Pos pos) const {
    return blockEntityCast<T>(getBlockEntity(pos));
  }
  void setBlockEntity(std::shared_ptr<BlockEntity> entity);
  void removeBlockEntity(Pos pos);
  void ensureBlockEntity(Pos pos, const BlockState &state);
  void notifyBlockEntityUpdate(Pos pos);
  template <class F>
  void forEachBlockEntityInChunk(ChunkTicketPos chunkPos, F &&visitor) const {
    forEachBlockEntityInChunk(chunkPos.x, chunkPos.z,
                              std::forward<F>(visitor));
  }
  template <class F>
  void forEachBlockEntityInChunk(int chunkX, int chunkZ, F &&visitor) const {
    const Chunk *chunk = chunkAt(chunkX, chunkZ);
    if (!chunk || chunk->blockEntities.empty())
      return;
    for (const auto &[pos, be] : chunk->blockEntities) {
      if (!be || be->removed)
        continue;
      if constexpr (std::is_invocable_v<F &, const Pos &,
                                        const std::shared_ptr<BlockEntity> &>) {
        visitor(pos, be);
      } else if constexpr (std::is_invocable_v<
                               F &, const std::shared_ptr<BlockEntity> &>) {
        visitor(be);
      } else {
        visitor(pos, *be);
      }
    }
  }

  BlockEntityTickManager &blockEntityTickers() noexcept {
    return *blockEntityTickers_;
  }
  const BlockEntityTickManager &blockEntityTickers() const noexcept {
    return *blockEntityTickers_;
  }
  void tickGenericBlockEntities();

  void setPistonEntity(Pos pos,
                       std::shared_ptr<PistonMovingBlockEntity> entity);
  void removePistonEntity(Pos pos, bool notify = true);
  std::shared_ptr<PistonMovingBlockEntity> pistonEntityAt(Pos pos) const;
  std::size_t pistonEntityCount() const noexcept;
  bool hasMovingPistons() const noexcept;
  std::size_t pistonTickerCount() const;
  std::size_t pendingPistonTickerCount() const;
  void mergePendingPistonTickers();
  void sweepPistonTickers();

  void setContainerEntity(Pos pos, std::shared_ptr<ContainerBlockEntity> entity,
                          bool registerTicker = false);
  void removeContainerEntity(Pos pos, bool dropContents = false,
                             bool notify = true);
  std::shared_ptr<ContainerBlockEntity> containerEntity(Pos pos) const;
  std::shared_ptr<ContainerBlockEntity> containerEntityAt(Pos pos) const {
    return containerEntity(pos);
  }
  void registerContainerTicker(Pos pos,
                               std::shared_ptr<ContainerBlockEntity> entity);
  void mergePendingContainerTickers();
  void sweepContainerTickers();
  void wakeHopperBlockWatchers(Pos pos);
  void wakeHopperItemWatchers(Vec3 pos);
  void watchHopperBlock(Pos pos, const std::shared_ptr<HopperBlockEntity> &hopper);
  void watchHopperItemSection(std::uint64_t sectionKey,
                              const std::shared_ptr<HopperBlockEntity> &hopper);
  // 实体阶段：对应原版 `EntityTickList` 按插入序遍历活跃映射表的语义。
  // 遍历期间新加入的实体在下一 tick 才开始执行；`tickEntities()` 遍历当前快照并跳过已移除实体。
  std::shared_ptr<Entity> addEntity(std::shared_ptr<Entity> entity);
  std::shared_ptr<Entity> addEntityWithId(std::shared_ptr<Entity> entity,
                                          int fixedId);
  bool registerSubEntity(Entity &subEntity);
  void unregisterSubEntity(Entity &subEntity);
  // 服务端协议玩家与 `World` 实体共享这一单调递增的 ID 命名空间，
  // 确保在实体移除与玩家断线重连后运行时实体 ID 仍保持唯一。
  int allocateEntityId();
  void removeEntity(const std::shared_ptr<Entity> &entity);
  void broadcastEntityEvent(const Entity &entity, std::uint8_t eventId);
  void broadcastEntityEvent(const Entity &entity, std::uint8_t eventId,
                            std::uint8_t scope);
  void broadcastEntityEventToTrackingOnly(const Entity &entity,
                                          std::uint8_t eventId);
  void sendEntityEventToSelf(const Entity &entity, std::uint8_t eventId);
  bool detachEntityForDimensionTransfer(const std::shared_ptr<Entity> &entity);
  struct PendingPortalTransfer {
    std::shared_ptr<Entity> entity;
    Pos portalEntryPos{};
    PortalKind kind = PortalKind::NetherPortal;
  };
  void queuePortalTransfer(Entity &entity, Pos entryPos,
                           PortalKind kind = PortalKind::NetherPortal);
  bool hasPendingPortalTransfer(int entityId) const noexcept;
  std::vector<PendingPortalTransfer> takePendingPortalTransfers();
  // === S-0：玩家视图与候选刷怪区块枚举 ===
  // 对应 `ServerLevel.players()`：世界里全部服务端玩家实体（含旁观者）。
  // 返回裸指针以保证零分配；顺序与 `World::entities` 的插入顺序一致。
  std::vector<Entity *> players() const;
  // 刷怪专用的非旁观者玩家视图（`ChunkMap.playerIsCloseEnoughForSpawning` 排除旁观者，
  // 局域上限 `LocalMobCapCalculator` 同样只看非旁观者玩家）。
  std::vector<Entity *> nonSpectatorPlayers() const;
  bool hasNonSpectatorPlayers() const noexcept {
    return playerGrid_.hasNonSpectatorPlayers();
  }
  const PlayerSpatialGrid &playerGrid() const noexcept { return playerGrid_; }
  template <class Fn> void forEachNonSpectatorPlayer(Fn &&fn) const {
    playerGrid_.forEachNonSpectatorPlayer(std::forward<Fn>(fn));
  }
  template <class Fn>
  void forEachNonSpectatorPlayerInRadius(Vec3 center, double radius,
                                         Fn &&fn) const {
    playerGrid_.forEachNonSpectatorPlayerInRadius(center, radius,
                                                  std::forward<Fn>(fn));
  }
  /// 对应 `EntityGetter.getNearestPlayer(Entity, double)` + `EntitySelector.NO_SPECTATORS`：
  /// 返回距离平方最近的非旁观者玩家；`maxDistance < 0` 表示不设上限（原版 -1.0）。
  /// `Mob::checkDespawn` 依赖它复刻「128/64 格即时清除 + 32 格 noActionTime 归零」。
  Entity *getNearestPlayer(const Entity &source, double maxDistance) const;
  Entity *getNearestPlayer(Vec3 pos, double maxDistance) const;
  /// 对应 `LevelReader.containsAnyLiquid(AABB)`：按 AABB 覆盖的全部整数格遍历，
  /// 任意格子的流体状态非空即返回 true。用于 `Mob::checkSpawnObstruction`。
  bool containsAnyLiquid(const Aabb &box) const;
  // 对应 `DistanceManager.getNaturalSpawnChunkCount()`：所有玩家（含旁观者）周围
  // Chebyshev 区块距离 `<= 8` 的区块并集大小（`NaturalSpawner.SPAWN_DISTANCE_CHUNK`）。
  int spawnableChunkCount() const;
  // 对应 `ChunkMap.collectSpawningChunks`：候选集内仅保留存在「非旁观者玩家，且
  // 区块中心 (`chunkX*16+8`, `chunkZ*16+8`) 到该玩家 XZ 欧氏距离 `< 128`」的区块。
  // 结果按 (x, z) 升序排序以保证确定性（原版随后会用 `level.random` 洗牌）。
  std::vector<std::pair<int, int>> collectSpawningChunks() const;

  // 对应 `EntitySectionStorage.getEntities`：仅访问与包围盒重叠的区段，结果保持区段内部插入顺序。
  std::vector<Entity *> entitiesIn(const Aabb &box) const;
  // 按位平面掩码（`EntitySectionFlag`）就地访问重叠区段内的匹配实体，回调返回 false 可提前中止。
  // 之所以提供基于位平面掩码的零分配回调，是为了避免高频碰撞/查询构造临时 `std::vector<Entity*>`。
  template <class F>
  bool forEachEntityInFlags(const Aabb &box, std::uint8_t anyFlagsMask,
                            F &&visitor) const {
    using Fn = std::remove_reference_t<F>;
    struct Dispatch {
      static bool call(void *ctx, Entity &entity) {
        if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>,
                                     bool>) {
          return (*static_cast<Fn *>(ctx))(entity);
        } else {
          (*static_cast<Fn *>(ctx))(entity);
          return true;
        }
      }
    };
    return visitEntitiesInFlags(box, anyFlagsMask, &visitor, &Dispatch::call);
  }
  // 对齐原版 `EntitySection` / `ClassInstanceMultiMap` 按实体类型分桶查询：
  // 先在世界级与区段级 O(1) 位图剪枝，再仅遍历目标类型位平面（零堆分配、严格保持插入序）。
  template <class F>
  bool forEachEntityOfTypes(const Aabb &box,
                            std::span<const std::uint16_t> typeIds,
                            F &&visitor) const {
    using Fn = std::remove_reference_t<F>;
    struct Dispatch {
      static bool call(void *ctx, Entity &entity) {
        if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>,
                                     bool>) {
          return (*static_cast<Fn *>(ctx))(entity);
        } else {
          (*static_cast<Fn *>(ctx))(entity);
          return true;
        }
      }
    };
    return visitEntitiesOfTypes(box, typeIds, &visitor, &Dispatch::call);
  }
  const EntitySectionBucket *findEntitySectionBucket(std::uint64_t key) const;
  const EntitySectionStorage &entitySectionStorage() const noexcept;
  EntitySectionManager &entitySectionManager() noexcept;
  const EntitySectionManager &entitySectionManager() const noexcept;
  // 查询区块范围 `[minX,maxX] x [minZ,maxZ]` 全高度内的实体并按实体 ID（生成顺序）排序。
  // 使 `ChunkMap` 追踪器只需扫描玩家可见范围内的区块，而不必遍历整个世界的实体列表。
  std::vector<Entity *> entitiesInSectionRange(int minX, int maxX, int minZ,
                                               int maxZ) const;
  struct ItemEntitySnapshotResult {
    std::vector<entity_codec::EntityRecord> records;
    bool hasUnsupported = false;
    std::string detail;
  };
  ItemEntitySnapshotResult snapshotChunkItemEntities(int chunkX,
                                                      int chunkZ) const;
  // 仅用于测试的视图：返回单个区块内紧凑实体序列的持久 UUID 顺序。
  std::vector<std::array<std::int32_t, 4>>
  chunkEntityOrderForTest(int chunkX, int chunkZ) const;
  bool hasEntityUuid(const std::array<std::int32_t, 4> &uuid) const;
  std::vector<std::shared_ptr<Entity>> entities;
  int nextEntityId = 1;
  Random random;
  std::uint64_t seed = 0;
  void setSeed(std::uint64_t value);
  std::vector<VoxelShape> blockCollisions(const Aabb &box);
  // 与 `blockCollisions` 查询等价，但直接将世界空间包围盒写入 `out`，
  // 避免在高频物理路径中为每个格子构造临时 `VoxelShape` 向量（原版 `BlockCollisions` 迭代器开销）。
  void collectCollisionBoxes(const Aabb &box, std::vector<ShapeBox> &out,
                             const Entity *source = nullptr);
  // 与 `collectCollisionBoxes` 几何等价的零分配早退判定：命中第一个相交碰撞盒即返回 true。
  bool hasBlockCollision(const Aabb &box,
                         const Entity *source = nullptr) const;
  // 实体向下运动时的快速地面支撑检查：先直接探测脚下中心格是否为整格实体方块，
  // 若已贴合顶面则立即返回 `0.0`，使地面行走/静止实体跳过完整的体素碰撞盒收集。
  std::optional<double>
  tryCollideSupportingBlockY(const Aabb &box, double movementY,
                             const Entity *source = nullptr) const;
  // 按单轴滑移碰撞裁剪移动距离：直接沿目标轴步进扫掠网格与移动活塞，
  // 随碰随缩窄步长区间，从而省去预先物化整个包围盒内所有碰撞体素向量的分配与遍历开销。
  double collideBlocksOnAxis(int axis, const Aabb &box, double distance,
                             const Entity *source = nullptr) const;
  // 自动上台阶（step-up）的快速拒止预检：检查水平移动前方覆盖的整数格子柱是否全为整格阻挡，
  // 若已被整墙完全挡死，则提前放弃昂贵的台阶候选高度收集与二次轴向重算。
  bool isStepUpFullyBlocked(const Aabb &groundedBox, float maxStep,
                            Vec3 movementStep,
                            const Entity *source = nullptr) const;
  // 单遍 `LivingEntity` 挤压（cramming）统计与双向推挤计算：
  // 借助 `EntitySectionBucket` 的 `active & pushable` 位平面交集在单次区段扫描中同时统计拥挤实体数
  // 并将互推冲量累加到自身（`selfAccX`/`selfAccZ`）与非载具邻居，避免先收集列表再逐个推挤的二次遍历与堆分配。
  // 对常规可推挤实体（`simplePushTarget`）走 SoA 快路径，直接将互推冲量施加到对方 `deltaMovement`。
  int pushLivingEntities(Entity &self, const Aabb &box, bool applyPush,
                         bool selfCanReceivePush, bool selfPassenger,
                         const Entity *selfRoot, double sx, double sz,
                         double &selfAccX, double &selfAccZ,
                         bool &anySelfPush);
  // Matches EntitySelector.pushableBy (EntitySelector.java:27-52):
  // checks spectator, isPushable(), and scoreboard team collision rules.
  bool isEntityPushableBy(const Entity &pusher, const Entity &candidate) const;
  std::vector<ShapeBox> getEntityCollisions(const Entity *source,
                                            const Aabb &box) const;
  void collectEntityCollisions(const Entity *source, const Aabb &box,
                               std::vector<ShapeBox> &out) const;
  void collectWorldBorderCollisions(const Entity *source, const Aabb &box,
                                    std::vector<ShapeBox> &out) const;
  bool hasEntityCollision(const Entity *source, const Aabb &box) const;
  std::optional<Pos> findSupportingBlock(const Entity &source,
                                         const Aabb &box);
  std::optional<Vec3> findFreePosition(const Entity *source,
                                       const Aabb &allowedCenters,
                                       Vec3 preferredCenter, double sizeX,
                                       double sizeY, double sizeZ);
  bool noCollision(const Aabb &box);
  bool noCollision(const Entity *source, const Aabb &box);
  bool clip(Vec3 from, Vec3 to);
  BlockHitResult clipBlock(Vec3 from, Vec3 to, bool fluidsOnly = false);
  // Matches ClipContext.Block.VISUAL (transparent/glass blocks have empty visual shape).
  BlockHitResult clipBlockVisual(Vec3 from, Vec3 to);
  BlockHitResult clipBlockIncludingBorder(Vec3 from, Vec3 to,
                                          bool fluidsOnly = false,
                                          const Entity *entity = nullptr);
  BlockHitResult clipBlockAndSourceFluid(Vec3 from, Vec3 to,
                                         const Entity *entity = nullptr);
  BlockHitResult clipFallDamageResetting(Vec3 from, Vec3 to,
                                         const Entity *entity) const;
  std::optional<EntityHitResult>
  clipEntity(const Entity *source, Vec3 from, Vec3 to, const Aabb &searchBox,
             const std::function<bool(const Entity &)> &filter = {}) const;
  void tickEntities();
  // 实体生成辅助接口：在安装真实实体的同时记录可观测的生成日志条目。
  void spawnItem(Pos pos, const std::string &item, int count = 1,
                 bool defaultPickupDelay = true);
  void spawnItem(Pos pos, const ItemStack &stack,
                 bool defaultPickupDelay = true);
  void spawnItemAt(Vec3 pos, const std::string &item, int count = 1,
                   bool defaultPickupDelay = true);
  void spawnItemAt(Vec3 pos, const ItemStack &stack,
                   bool defaultPickupDelay = true);
  // 26.1 `Block.getDrops` / `Block.dropResources` 统一入口（经 `World::lootTables()` 求值）。
  std::vector<ItemStack> evaluateBlockLoot(Pos pos, const BlockState &state,
                                           const BlockLootOptions &opts = {});
  void dropBlockLoot(Pos pos, const BlockState &state,
                     const BlockLootOptions &opts = {});
  // 对应 `Block.getDrops(state, serverLevel, pos, blockEntity, entity, tool)`：
  // 优先走方块的 `GetDropsFn` 覆写，没有覆写时回退到战利品表。
  // 调用方通常应使用 `dropBlockLoot`，它同时负责生成物品实体。
  std::vector<ItemStack> getBlockDrops(Pos pos, const BlockState &state,
                                      const BlockLootOptions &opts = {});
  // 对应 `BlockBehaviour.spawnAfterBreak(state, serverLevel, pos, tool,
  // dropExperience)`：只做经验球等非物品产出的副作用，由方块自己的
  // `SpawnAfterBreakFn` 槽位实现；物品掉落仍由 `dropBlockLoot` 负责。
  // 受 `gameRule blockDrops` 门控（对应 `Block.popExperience` 里的检查）。
  void spawnAfterBreak(Pos pos, const BlockState &state,
                       const ItemStack *tool, bool dropExperience);
  void spawnPrimedTnt(Vec3 pos, int fuse = 80);
  void spawnFallingBlock(Vec3 pos, const BlockState &state);
  void spawnMinecart(Vec3 pos);
  // 对应 `TntBlock.prime` 后接 `Level.removeBlock(pos, false)`。
  bool primeTntBlock(Pos pos, LivingEntity *igniter = nullptr);
  // 对应原版 `ServerExplosion`：包含 TNT 威力、伤害计算、火焰生成、方块破坏与来源伤害归因。
  // `source` 与 `damageSource` 均可为空；未显式传入 `damageSource` 时按 `Explosion.getDefaultDamageSource` 推导直接/间接来源实体。
  ExplosionResult explode(
      Entity *source, Vec3 center, float radius, bool fire,
      const DamageSource *damageSource = nullptr,
      std::optional<ExplosionInteraction> interaction = std::nullopt,
      const ExplosionDamageCalculator *damageCalculator = nullptr);
  ExplosionResult explodeTriggerBlock(Entity *source, Vec3 center, float radius,
                                      float knockbackMultiplier = 1.22f);
  const ExplosionResult &lastExplosionResult() const noexcept {
    return lastExplosionResult_;
  }
  // 仅用于差分测试：关闭爆炸的栈上 2-bit 网格快路径，强制逐格读取区段缓存。
  // 默认 false；开关只影响读取路径，射线消耗的随机数与判定结果必须完全一致。
  bool disableExplosionGrid = false;
  // 对应 `PistonMovingBlockEntity` 的 `ThreadLocal` `NOCLIP` 守卫。
  // 置位期间，运动方向匹配的移动活塞在碰撞查询中对被推动实体忽略其已移动状态的碰撞形状。
  std::optional<Direction> pistonNoClip;
  // 26.1 游戏规则运行时快照（由 `ServerWorldSet` / `/gamerule` 注入，保持按值访问零间接开销）。
  // Runtime-only simulation option. Never persisted as a vanilla game rule.
  bool immediateMobRemoval = false;
  WorldGameRules rules{};
  void applyGameRules(const WorldGameRules &r) noexcept { rules = r; }
  // 26.1 ServerLevel.emptyTime / resetEmptyTime：空维度停跑门控（默认关闭以保持离线无玩家单测兼容）。
  bool emptyTimePauseEnabled = false;
  int emptyTime() const noexcept { return emptyTime_; }
  void resetEmptyTime() noexcept { emptyTime_ = 0; }
  // 命令方块执行器（见 `CommandBlockExecutorFn`）；由 `tuff_server` 的指令调度器注入。
  CommandBlockExecutorFn commandBlockExecutor = nullptr;
  bool waterEvaporates = false;
  bool fastLava = false;
  std::vector<Vec3> fireSpreadPlayerPositions;
  bool traceUpdates = false;
  // === S-0：运行期自然刷怪（`NaturalSpawner` / `Mob.checkDespawn`）的世界级前置状态 ===
  // 对应 `Level.getDifficulty()` / `LevelData.getDifficulty()`。
  Difficulty difficulty = Difficulty::Normal;
  // 对应 `LevelData.getSpawnPos()`（`level.dat` 的 `SpawnX/SpawnY/SpawnZ` 或 `spawn.pos`），
  // 由 `ServerWorldSet` 启动时通过 `setWorldSpawn` 注入；独立构造的空 `World` 默认为 `{0, 64, 0}`。
  Pos worldSpawn{0, 64, 0};
  float worldSpawnYaw = 0.0f;
  float worldSpawnPitch = 0.0f;
  // 对应 `Level.getSkyDarken()`（0..15）。26.1 由 `EnvironmentAttributes.SKY_LIGHT_LEVEL`
  //（`Timelines.OVERWORLD_DAY`）与雨/雷天气调制共同派生；若测试通过 `setSkyDarken` 或直接写入 `skyDarken` 覆写，则保留测试覆写。
  int skyDarken = 0;
  // 对应 `NaturalSpawner.SPAWN_DISTANCE_CHUNK` / `SPAWN_DISTANCE_BLOCK` / `MIN_SPAWN_DISTANCE`。
  static constexpr int kSpawnDistanceChunk = 8;
  static constexpr int kSpawnDistanceBlock = 128;
  static constexpr int kMinSpawnDistance = 24;

  // === S-2：刷怪位置判定所需的维度/天气状态 ===
  // 对应 LevelReader.getSeaLevel()：26.1 由 NoiseGeneratorSettings.seaLevel 提供（内置维度 63）。
  // TODO(S-3): 尚未从 NoiseGeneratorSettings / level.dat 接线，由调用方（server_worlds）显式设置。
  int seaLevel = 63;
  void setSeaLevel(int value) noexcept { seaLevel = value; }
  WeatherState &weather() noexcept { return weather_; }
  const WeatherState &weather() const noexcept { return weather_; }

  bool canHaveWeather() const noexcept;
  float getRainLevel(float partial = 1.0f) const noexcept {
    return weather_.oRainLevel +
           partial * (weather_.rainLevel - weather_.oRainLevel);
  }
  float getThunderLevel(float partial = 1.0f) const noexcept {
    return (weather_.oThunderLevel +
            partial * (weather_.thunderLevel - weather_.oThunderLevel)) *
           getRainLevel(partial);
  }
  void setRainLevel(float value) noexcept;
  void setThunderLevel(float value) noexcept;
  bool isRaining() const noexcept {
    return canHaveWeather() && static_cast<double>(getRainLevel(1.0f)) > 0.2;
  }
  bool isThundering() const noexcept {
    return canHaveWeather() && static_cast<double>(getThunderLevel(1.0f)) > 0.9;
  }
  void bindSharedWeather(std::shared_ptr<SharedWeatherData> shared,
                         bool ownsCycle) noexcept;
  void syncWeatherFromShared() noexcept;
  void syncSharedFromWeather() noexcept;
  void setWeatherParameters(int clearTime, int rainTimeVal, bool isRainingVal,
                            bool isThunderingVal) noexcept;
  void prepareWeather() noexcept;
  void resetWeatherCycle() noexcept;
  void advanceWeatherCycle();
  void setThundering(bool value) noexcept {
    weather_.thundering = value;
    if (weather_.sharedData)
      weather_.sharedData->thundering = value;
  }
  void setBaseSkyLightLevel(float value) noexcept {
    weather_.baseSkyLightLevel =
        value < 0.0f ? 0.0f : (value > 15.0f ? 15.0f : value);
    skyDarkenOverride_ = false;
  }
  float baseSkyLightLevel() const noexcept {
    return weather_.baseSkyLightLevel;
  }
  void updateSkyBrightness() noexcept;
  void syncSkyAndMoonFromTime(bool updateSky = false) noexcept;
  int getHeight(HeightmapType type, int blockX, int blockZ) const;
  bool canSeeSky(Pos pos) const;
  Precipitation precipitationAt(Pos pos) const;
  bool isRainingAt(Pos pos) const {
    return precipitationAt(pos) == Precipitation::Rain;
  }
  void tickPrecipitation(Pos pos);
  Pos findLightningTargetAround(Pos pos);
  void tickThunderAtChunk(int chunkX, int chunkZ);
  // 对应 26.1 EnvironmentAttributes.SURFACE_SLIME_SPAWN_CHANCE：沼泽地表史莱姆生成概率。
  // 由当前月相衍生：`moonBrightness() * 0.5F`（0.0..0.5），若测试显式覆写则保留。
  float surfaceSlimeSpawnChance = 0.5f;
  void setSurfaceSlimeSpawnChance(float value) noexcept {
    surfaceSlimeSpawnChance = value;
    surfaceSlimeChanceOverride_ = true;
    lastAutoSurfaceSlimeChance_ = value;
  }
  void clearSurfaceSlimeSpawnChanceOverride() noexcept {
    surfaceSlimeChanceOverride_ = false;
  }
  // S-5：CustomSpawnerSet 在原版只挂载在 minecraft:overworld（由 setDimension 维护）。
  bool customSpawnersEnabled = true;
  // 刷怪表来源（群系 spawners / spawn_costs、结构 spawn_overrides）。
  // nullptr 表示调用方未挂载世界生成注册表，此时运行期不刷怪
  // （写入 skippedNoRegistries 统计，不静默成功）。由 server_worlds 注入。
  const worldgen::WorldgenRegistries *spawnRegistries = nullptr;
  worldgen::ChunkGenerator *chunkGenerator = nullptr;
  // 对应 ServerChunkCache.tickChunks 的 tickSpawningChunks 段：
  // 无玩家/规则关闭时零分配提前返回；否则复用 scratch 容器构建
  // SpawnState、洗牌候选区块并逐块刷怪。World::tick() 经
  // tickChunks() 自动调用，位于随机刻之前。
  void tickNaturalSpawning();
  // S-5：对应 ServerLevel.tickCustomSpawners。位于 tickChunks 的随机刻之后；
  // spawnMobs 关闭时整段跳过（ServerChunkCache 只在 doMobSpawning 为真时调用）。
  // spawnEnemies = difficulty != Peaceful && spawnMobs && spawnMonsters。
  void tickCustomSpawners(bool spawnEnemies);
  worldgen::CustomSpawnerSet &customSpawners() noexcept {
    return *customSpawners_;
  }
  const worldgen::CustomSpawnerSet &customSpawners() const noexcept {
    return *customSpawners_;
  }
  // 26.1 ServerLevel 村庄袭击管理器与村庄 POI 判定（Raid / Raids）。
  Raids &raids() noexcept { return *raids_; }
  const Raids &raids() const noexcept { return *raids_; }
  // 26.1 ServerLevel 末地龙战管理器（EndDragonFight，仅末地维度启用或手动安装）。
  EndDragonFight *dragonFight() noexcept { return dragonFight_.get(); }
  const EndDragonFight *dragonFight() const noexcept {
    return dragonFight_.get();
  }
  EndDragonFight &ensureDragonFight();
  void setDragonFight(std::unique_ptr<EndDragonFight> fight);
  WorldBorder &worldBorder() noexcept;
  const WorldBorder &worldBorder() const noexcept;
  DataPackState &dataPacks() noexcept;
  const DataPackState &dataPacks() const noexcept;
  TriggerStore &triggers() noexcept;
  const TriggerStore &triggers() const noexcept;
  Raid *getRaidAt(Pos pos);
  const Raid *getRaidAt(Pos pos) const;
  bool isRaided(Pos pos) const;
  bool isVillage(Pos pos) const;
  bool isCloseToVillage(Pos pos, int sectionDistance) const;
  bool canStartRaidAt(Pos pos) const noexcept {
    (void)pos;
    // Matches 26.1 Raids.createOrExtendRaid -> EnvironmentAttributes.CAN_START_RAID
    // (Raids.java:111, DimensionTypes.java:84-95, 101-129): true in Overworld and End,
    // false in Nether unless overridden by dimension type attributes.
    return dimension_.canStartRaid;
  }
  // 对应 Level.getMoonBrightness(BlockPos) / DimensionType.MOON_BRIGHTNESS_PER_PHASE。
  int moonPhase() const noexcept {
    if (dimension_.hasFixedTime ||
        dimension_.defaultClock != "minecraft:overworld") {
      return 0;
    }
    const std::int64_t raw = dayTime();
    const std::int64_t mod = ((raw % 192000) + 192000) % 192000;
    return static_cast<int>(mod / 24000);
  }
  float moonBrightness(Pos pos = {}) const noexcept {
    (void)pos;
    static constexpr float kMoonBrightnessPerPhase[8] = {
        1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};
    return kMoonBrightnessPerPhase[moonPhase() & 7];
  }
  // 对应 ServerLevel.getCurrentDifficultyAt(pos) + DifficultyInstance.java:35-61。
  DifficultyInstance currentDifficultyAt(Pos pos) const noexcept;

  void setDifficulty(Difficulty value) noexcept { difficulty = value; }
  // `skyDarken` 的合法区间是 0..15（15 - skyLightLevel）。
  void setSkyDarken(int value) noexcept {
    skyDarken = value < 0 ? 0 : (value > 15 ? 15 : value);
    weather_.baseSkyLightLevel = 15.0f - static_cast<float>(skyDarken);
    weather_.lastUpdatedSkyDarken = skyDarken;
    skyDarkenOverride_ = true;
  }
  void clearSkyDarkenOverride() noexcept {
    skyDarkenOverride_ = false;
    syncSkyAndMoonFromTime(true);
  }
  // 逐刻推进天空光衰减（同时作为显式测试覆写使用）。
  void advanceSkyDarken(int delta) noexcept { setSkyDarken(skyDarken + delta); }
  void setWorldSpawn(Pos pos) noexcept { worldSpawn = pos; }
  float spawnAngle() const noexcept { return worldSpawnYaw; }
  void setWorldSpawnRotation(float yaw, float pitch = 0.0f) noexcept {
    worldSpawnYaw = yaw;
    worldSpawnPitch = pitch;
  }
  const std::string &worldSpawnDimension() const noexcept {
    return worldSpawnDimension_;
  }
  void setWorldSpawnDimension(std::string_view dimensionId) {
    worldSpawnDimension_ = dimensionId.empty()
                               ? std::string("minecraft:overworld")
                               : normalizeDimensionId(dimensionId);
  }
  void sendSystemMessage(int targetEntityId, const nbt::Tag &component,
                         bool overlay = false);
  void sendTitle(const TitleBroadcast &title);

  struct AdminCommandBroadcast {
    std::string senderName;
    std::string key;
    std::vector<std::string> args;
  };
  using AdminBroadcastCallback = std::function<void(
      const AdminCommandBroadcast &broadcast, const void *sourceOwner)>;
  void registerAdminBroadcastListener(const void *owner,
                                      AdminBroadcastCallback cb) {
    unregisterAdminBroadcastListener(owner);
    if (owner && cb)
      adminBroadcastListeners_.emplace_back(owner, std::move(cb));
  }
  void unregisterAdminBroadcastListener(const void *owner) {
    std::erase_if(adminBroadcastListeners_,
                  [owner](const auto &entry) { return entry.first == owner; });
  }
  void notifyAdminCommandBroadcast(const AdminCommandBroadcast &broadcast,
                                   const void *sourceOwner) const {
    const auto snapshot = adminBroadcastListeners_;
    for (const auto &[owner, cb] : snapshot) {
      (void)owner;
      if (cb)
        cb(broadcast, sourceOwner);
    }
  }

  Scoreboard &scoreboard();
  const Scoreboard &scoreboard() const;

  std::map<std::string, nbt::Tag, std::less<>> commandStorage;
  std::map<std::string, std::vector<std::string>, std::less<>> functions;
  std::map<std::string, std::vector<std::string>, std::less<>> functionTags;
  std::vector<ScheduledFunction> scheduledFunctions;

  void setSharedScheduledFunctions(
      std::shared_ptr<ScheduledFunctionQueue> queue,
      bool ownsTick = true) noexcept {
    sharedScheduledFunctions_ = std::move(queue);
    ownsScheduledFunctionTick_ = ownsTick;
  }
  const std::shared_ptr<ScheduledFunctionQueue> &
  sharedScheduledFunctions() const noexcept {
    return sharedScheduledFunctions_;
  }
  const std::vector<ScheduledFunction> &
  activeScheduledFunctions() const noexcept {
    return sharedScheduledFunctions_ ? sharedScheduledFunctions_->events
                                     : scheduledFunctions;
  }

  void scheduleFunction(std::string id, std::int64_t triggerTime, bool isTag,
                        bool replace);
  int clearScheduledFunction(std::string_view id);
  void registerFunction(std::string id, std::vector<std::string> commands);
  void registerFunctionTag(std::string tagId,
                           std::vector<std::string> targets);
  const std::vector<std::string> *findFunction(std::string_view id) const;
  const std::vector<std::string> *findFunctionTag(std::string_view tagId) const;

  void registerAdvancement(AdvancementDefinition def);
  const AdvancementDefinition *findAdvancement(std::string_view id) const;
  const std::map<std::string, AdvancementDefinition, std::less<>> &
  advancements() const;

  bool anyPlayerCloseEnoughForFireSpread(Pos pos) const;
  // 从已发布的 `LightService` 快照或持久化区块光照数据中读取局部原始总亮度 `max(block, max(0, sky - skyDarkening))` 与方块光 `LightLayer::BLOCK`。
  std::optional<int> rawBrightness(Pos pos) const;
  std::optional<int> rawBrightness(Pos pos, int skyDarkening) const;
  // 独立的单层读取（对应 `Level.getBrightness(LightLayer, BlockPos)`）：
  // `blockBrightness` 只读方块光，`skyBrightness` 只读天空光。二者绝不返回合成值，
  // 缺失光照数据时返回 `std::nullopt`（`rawBrightness` 才是 `max(block, sky)` 的合成查询）。
  std::optional<int> blockBrightness(Pos pos) const;
  std::optional<int> skyBrightness(Pos pos) const;
  // 对应 `LevelReader.getMaxLocalRawBrightness(pos, skyDarkening)`：
  // `max(blockLight, skyLight - skyDarkening)`；水平坐标超出 ±30000000 时返回 15。
  int maxLocalRawBrightness(Pos pos, int skyDarkening) const;
  int maxLocalRawBrightness(Pos pos) const {
    return maxLocalRawBrightness(pos, skyDarken);
  }
  // 对应 `Level.getBiome(BlockPos)` -> `BiomeManager.getBiome`：把方块坐标经 8 角点
  // 抖动插值映射回 4x4x4 Quart 网格的噪声群系（3D 缩放语义，不是直接查 Quart）。
  std::string_view getBiome(Pos pos) const;
  std::uint16_t sectionTickingBlockCountForTest(int chunkX, int sectionY,
                                                int chunkZ) const;
  std::uint16_t sectionFluidCountForTest(int chunkX, int sectionY,
                                         int chunkZ) const;
  std::uint8_t sectionStorageBitsForTest(int chunkX, int sectionY,
                                         int chunkZ) const;
  std::array<std::uint8_t, kRandomTickMinisectionCount>
  sectionRandomTickMinisectionsForTest(int chunkX, int sectionY,
                                       int chunkZ) const;

private:
  std::shared_ptr<const WorldTagBundle> tags_;
  std::shared_ptr<const BlockTagRegistry> blockTags_;
  std::uint64_t blockTagRevision_ = 0;
  std::shared_ptr<const LootTableRegistry> lootTables_;
  std::shared_ptr<const RecipeRegistry> recipeRegistry_;
  std::shared_ptr<RandomSequences> randomSequences_;
  std::optional<std::int64_t> randomSequenceSeedOverride_;
  void executeNeighbor(Pos pos, const BlockState &state,
                       const BlockRef &source, bool movedByPiston);
  BlockState updateShapeState(Pos pos, const BlockState &state,
                              Direction direction, Pos neighborPos,
                              const BlockState &neighbor);
  void shapeUpdate(Pos pos, Direction direction, Pos neighborPos,
                   const BlockState &neighbor, int flags, int limit);
  void tickBlockAt(Pos pos, const Block *expected);
  void tickFluidAt(Pos pos, const Fluid *expected);
  std::unique_ptr<LightChunkInput> makeLightChunkInput(int x, int z) const;
  void runEvents();
  // 统一区段：World 与 ProtoChunk 共用 chunk_section.hpp 的 Section 存储与计数。
  using Section = tuff::BlockSection;
  using SectionStorage = tuff::SectionStorage;
  using SectionStorage8 = tuff::SectionStorage8;
  using SectionStorage16 = tuff::SectionStorage16;

  static std::uint8_t minBitsForPaletteSize(std::size_t paletteSize) noexcept {
    return tuff::minBitsForPaletteSize(paletteSize);
  }
  static std::shared_ptr<SectionStorage>
  makeSectionStorageForBits(std::uint8_t bits) {
    return tuff::makeSectionStorageForBits(bits);
  }
  template <typename StoragePtr, typename Fn>
  static decltype(auto) visitSectionStorage(StoragePtr *base, Fn &&fn) {
    return tuff::visitSectionStorage(base, std::forward<Fn>(fn));
  }
  // BlockSection::get 已是不带 switch 的内联实现（2 的幂位宽 + 64 位字打包），
  // 这里直接转发，避免碰撞/支撑面热路径对每格做一次 visitSectionStorage 分派。
  static BlockState::Id readSectionCell(const Section &sec, int cell) noexcept {
    return sec.get(cell);
  }
  // World 区块别名：真实定义位于 chunk_map.hpp 的 WorldChunk。
  using Chunk = WorldChunk;
  static int chunkIndex(int v) {
    // C++20 中有符号算术右移对负坐标执行向下取整。
    return v >> 4;
  }
  static std::uint64_t chunkKey(int x, int z) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
           static_cast<std::uint32_t>(z);
  }
  int sectionIndex(int y) const { return (y - minY_) >> 4; }
  Chunk *chunkAt(int x, int z);
  const Chunk *chunkAt(int x, int z) const;
  const Chunk *chunkAtCached(int x, int z) const;
  Chunk *findChunkForBlockEntity(int chunkX, int chunkZ) const;
  // 爆炸、碰撞与计划刻容器往往反复访问相邻的少数几个区块；由于 `unordered_map` 节点地址稳定，
  // 维护一个 64 槽的最近区块直映缓存（外加最近访问的区段缓存）可在 `getBlock` 热路径中跳过哈希探针与桶取模。
  struct ChunkCacheSlot {
    std::uint64_t key = 0;
    const Chunk *chunk = nullptr;
    bool valid = false;
  };
  struct BlockReadCache {
    std::array<ChunkCacheSlot, 64> chunks{};
    std::uint64_t sectionKey = 0;
    int sectionIndex = -1;
    const Section *section = nullptr;
    BlockReadCache() = default;
    // 移动 `World` 时必须清空双方读缓存，防止指针悬空指向旧 `World` 的存储；缓存重建开销极低。
    BlockReadCache(BlockReadCache &&other) noexcept { other.reset(); }
    BlockReadCache &operator=(BlockReadCache &&other) noexcept {
      reset();
      other.reset();
      return *this;
    }
    void reset() noexcept {
      chunks = {};
      sectionIndex = -1;
      section = nullptr;
    }
  };
  struct TickingChunkEntry {
    std::uint64_t key = 0;
    Chunk *chunk = nullptr;
    int x = 0;
    int z = 0;
  };
  // BiomeManager.obfuscateSeed 的 SHA-256 结果按世界种子缓存一次。原版只在服务器
  // 启动时算一次并把 long 传给所有 Level 复用（26.1 MinecraftServer.java:460），
  // 而不是每次 getBiome 重算。
  mutable bool biomeZoomSeedValid_ = false;
  mutable std::uint64_t biomeZoomSeedSource_ = 0;
  mutable std::int64_t biomeZoomSeed_ = 0;
  mutable BlockReadCache blockReadCache_;
  std::unique_ptr<ChunkMap> chunkMap_;
  void invalidateChunkCaches(std::uint64_t key,
                             WorldChunk *expected = nullptr) noexcept;
  // 维护所有 `randomTickingSectionMask != 0` 的已加载区块：按 `key` 懒排序以保证随机刻迭代顺序确定，
  // 同时借助 `Chunk::randomTickIndex` 支持 O(1) swap-and-pop 增删。
  std::vector<TickingChunkEntry> randomTickingChunks_;
  std::vector<TickingChunkEntry> randomTickChunkScratch_;
  std::vector<TickingChunkEntry> loadedChunksSorted_;
  std::uint64_t cachedWorldIndexRevision_ = ~std::uint64_t{0};
  bool randomTickingDirty_ = false;
  WeatherState weather_{};
  std::unique_ptr<WorldObservers> observers_;
  // 对应 26.1 `Level.soundSeedGenerator`：独立于模拟主随机流 `World::random`，
  // 避免在挂载网络观测器时因播放音效改变红石/生物/流体随机序列。
  Random soundSeedGenerator_{0};
  std::uint32_t randValue_ = 0x61c88647u;
  int nextRandomBlockIndex();
  void addRandomTickingChunk(Chunk &chunk, std::uint64_t key);
  void removeRandomTickingChunk(Chunk &chunk);
  void updateChunkRandomTickMask(Chunk &chunk, std::uint64_t key,
                                 int sectionIdx, bool sectionTicking);
  void reconcilePoiFromChunk(int cx, int cz, const Chunk &chunk,
                             bool markDirtyOnChange = false);
  void tickChunks();
  void tickRandomTickingChunks();
  // S-4：DistanceManager.getNaturalSpawnChunkCount 的零分配版本（复用 keys）。
  int spawnableChunkCountInto(std::vector<std::uint64_t> &keys) const;
  // S-4：ChunkMap.collectSpawningChunks 的复用缓冲版本（输出按 (x,z) 升序）。
  void collectSpawningChunksInto(std::vector<std::pair<int, int>> &out) const;
  void collectSpawningChunksInto(
      std::vector<worldgen::SpawningChunkCandidate> &out) const;
  // 跨刻复用的刷怪容器（候选区块、类别表、SpawnState、
  // LocalMobCapCalculator）；懒初始化，无玩家时永不分配。
  std::unique_ptr<worldgen::NaturalSpawnScratch> naturalSpawnScratch_;
  // S-5 的五个 CustomSpawner 与可观察统计；以不透明指针持有以移除重头文件依赖。
  std::unique_ptr<worldgen::CustomSpawnerSet> customSpawners_;
  void tickDenseRandomTickSection(int chunkX, int sectionBaseY, int chunkZ,
                                  Section &section, int tickSpeed,
                                  RandomTickAccess &access);
  void tickRandomChunkSection(int chunkX, int sectionY, int chunkZ,
                              Section &section, int tickSpeed,
                              RandomTickAccess &access);
  // 对应原版 `PersistentEntitySectionManager` + `EntitySectionStorage` + `EntityTickList`：
  // 通过 `unique_ptr` 持有以保证 `World` 移动构造/赋值时地址稳定，实体 `levelCallback_` 无需逐个重绑。
  std::unique_ptr<EntitySectionManager> entityManager_;
  // ServerLevel.navigatingMobs: accessible mobs only, independent of ticking.
  // Weak ownership keeps unload/removal and reentrant notifications safe.
  std::map<Entity *, std::weak_ptr<Entity>> navigatingMobs_;
  void setNavigationTracked(Entity &entity, bool tracked);
  void notifyNavigationBlockChanged(Pos pos, BlockState old, BlockState state);
  PlayerSpatialGrid playerGrid_;
  bool visitEntitiesInFlags(const Aabb &box, std::uint8_t anyFlagsMask,
                            void *ctx, bool (*callback)(void *, Entity &)) const;
  bool visitEntitiesOfTypes(const Aabb &box,
                            std::span<const std::uint16_t> typeIds, void *ctx,
                            bool (*callback)(void *, Entity &)) const;
  friend class EntitySectionManager;
  void notifyEntityRemoved(Entity &entity);
  void onPlayerMoved(Entity &player);
  void onPlayerSpectatorChanged(Entity &player);
  int minY_, maxY_;
  DimensionTypeSpec dimension_ = overworldDimensionType();
  std::string dimensionId_ = "minecraft:overworld";
  std::string worldSpawnDimension_ = "minecraft:overworld";
  bool handlingTick_ = false;
  bool insideFluidTick_ = false;
  std::uint64_t fluidDispatches_ = 0, fluidWrites_ = 0;
  std::int64_t time_ = 0;
  std::int64_t lastInhabitedUpdate_ = 0;
  bool externalGameTime_ = false;
  std::optional<std::int64_t> dayTime_;
  // 对应 `Level.nextSubTickCount`：单调递增的微刻序号，仅用于同刻同优先级计划刻的确定性排序，不持久化。
  std::int64_t subTickCount_ = 0;
  // 对应 `LevelChunkTicks<ScheduledTick>`（按 `DRAIN_ORDER` 排序的逐区块优先队列 + `(pos, target)` 去重哈希集）
  // 与 `LevelTicks<ScheduledTick>`（区块容器索引、`nextTickForContainer` 与 `containersToTick`/`toRunThisTick` 排空状态）。
  // `ServerLevel` 为方块和流体各持有一份独立实例，故在 `engine.cpp` 中以模板完整定义以隐藏容器细节。
  std::unique_ptr<BlockTickQueue> tickQueue_;
  // 对应 `ServerLevel.fluidTicks`：拥有独立 65536 每刻上限的第二个 `LevelTicks` 队列，
  // 在方块计划刻之后、区块随机刻之前收集并执行。
  std::unique_ptr<FluidTickQueue> fluidTickQueue_;
  mutable std::mutex lightServiceMutex_;
  std::shared_ptr<LightService> lightService_;
  struct CleanupRegistryHandle;
  std::unique_ptr<CleanupRegistryHandle> cleanup_;
  void registerTickCleanupTasks();
  void registerLightCleanupTask();
  void unregisterLightCleanupTask();
  struct PendingPortalTransferId {
    int entityId = 0;
    Pos entryPos{};
    PortalKind kind = PortalKind::NetherPortal;
  };
  std::vector<PendingPortalTransferId> pendingPortalTransferIds_;
  std::unique_ptr<PoiStorage> poiStorage_;
  const LightOpticalTable *lightOptical_ = nullptr;

  std::shared_mutex *directResizeMutex(const Chunk &chunk) const noexcept {
    return (lightService_ || (chunkMap_ && chunkMap_->worldGenEnabled()))
               ? chunk.resizeMutex
               : nullptr;
  }
  bool inWorldTick_ = false;
  bool inTickEntities_ = false;
  bool runsNormally_ = true;
  mutable bool wireShouldSignal_ = true;
  std::deque<TorchToggle> recentTorchToggles_;
  std::vector<LightCellUpdate> pendingLightCells_;
  std::vector<std::uint64_t> pendingLightChunkKeys_;
  std::vector<std::uint64_t> dirtyCompactChunkKeys_;
  void markSectionDirtyForCompaction(Chunk &chunk, std::uint64_t key, int si);
  void flushPendingLightCells();
  template <class OnHit>
  bool visitBlockCollisions(const Aabb &box, double shrinkEps, OnHit &&onHit,
                            const Entity *source = nullptr) const;

  friend class ChunkMap;
  friend class WorldChunkManager;
  friend void pistonForgetWorld(World &);
  void registerBlockEntityForTicking(
      const std::shared_ptr<BlockEntity> &entity);
  void installLoadedBlockEntity(Chunk &chunk,
                                std::shared_ptr<BlockEntity> entity);
  void clearChunkBlockEntities(Chunk &chunk);
  bool installManagedChunk(
      int x, int z, std::shared_ptr<Chunk> chunk,
      const std::vector<ScheduledTick> &blockTicks,
      const std::vector<std::pair<ScheduledTick, FluidRef>> &fluidTicks,
      std::span<const std::shared_ptr<PistonMovingBlockEntity>> pistons = {},
      std::span<const std::shared_ptr<Entity>> itemEntities = {},
      std::span<const std::shared_ptr<Entity>> tntEntities = {},
      std::span<const nbt::Tag> blockEntityTags = {},
      const std::optional<DecodedPoiChunk> &decodedPoi = std::nullopt);
  bool installManagedChunk(
      int x, int z, Chunk &&chunk,
      const std::vector<ScheduledTick> &blockTicks,
      const std::vector<std::pair<ScheduledTick, FluidRef>> &fluidTicks,
      std::span<const std::shared_ptr<PistonMovingBlockEntity>> pistons = {},
      std::span<const std::shared_ptr<Entity>> itemEntities = {},
      std::span<const std::shared_ptr<Entity>> tntEntities = {},
      std::span<const nbt::Tag> blockEntityTags = {},
      const std::optional<DecodedPoiChunk> &decodedPoi = std::nullopt) {
    return installManagedChunk(
        x, z, std::make_shared<Chunk>(std::move(chunk)), blockTicks, fluidTicks,
        pistons, itemEntities, tntEntities, blockEntityTags, decodedPoi);
  }
  bool removeManagedChunk(int x, int z, std::string &error,
                          bool allowTransientDrop = false);
  bool managedChunkPersistenceState(int x, int z, std::string &reason) const;
  bool managedChunkTransientUnloadState(int x, int z,
                                        std::string &reason) const;

  // 对应 `ServerLevel.blockEvents`（`ObjectLinkedOpenHashSet`）与重调度列表。
  std::unique_ptr<BlockEventQueue> blockEventQueue_;
  std::int64_t nextSubTickCount();

  struct NeighborUpdaterDeleter {
    void operator()(CollectingNeighborUpdater *p) const noexcept;
  };
  static std::unique_ptr<CollectingNeighborUpdater, NeighborUpdaterDeleter>
  makeNeighborUpdater(int maxUpdates);
  friend struct WorldNeighborHooks;
  friend struct WorldBlockMutationHooks;
  friend struct WorldUpdateOrDestroyHooks;
  friend struct WorldEntityTickHooks;
  std::unique_ptr<CollectingNeighborUpdater, NeighborUpdaterDeleter>
      neighborUpdater_;

  std::unique_ptr<WorldDiagnostics> diagnostics_;
  std::unique_ptr<BlockEntityTickManager> blockEntityTickers_;

  struct GameEventDispatcherDeleter {
    void operator()(GameEventDispatcher *p) const noexcept;
  };
  static std::unique_ptr<GameEventDispatcher, GameEventDispatcherDeleter>
  makeGameEventDispatcher();
  std::unique_ptr<GameEventDispatcher, GameEventDispatcherDeleter>
      gameEventDispatcher_;

  struct ExplosionWorkspaceDeleter {
    void operator()(ExplosionWorkspace *p) const noexcept;
  };
  std::unique_ptr<ExplosionWorkspace, ExplosionWorkspaceDeleter>
      explosionWorkspace_;
  ExplosionResult lastExplosionResult_;
  std::unique_ptr<Raids> raids_;
  std::unique_ptr<EndDragonFight> dragonFight_;
  std::unique_ptr<WorldBorder> worldBorder_;
  std::unique_ptr<DataPackState> dataPacks_;
  std::unique_ptr<TriggerStore> triggers_;
  phmap::flat_hash_map<int, MapItemSavedData> maps_;
  int nextMapId_ = 0;
  std::unique_ptr<Scoreboard> scoreboard_;
  mutable std::map<std::string, AdvancementDefinition, std::less<>>
      advancements_;
  mutable bool defaultAdvancementsSeeded_ = false;
  void ensureDefaultAdvancements() const;
  std::uint64_t nextScheduledFunctionSeq_ = 1;
  std::shared_ptr<ScheduledFunctionQueue> sharedScheduledFunctions_;
  bool ownsScheduledFunctionTick_ = true;
  bool skyDarkenOverride_ = false;
  bool surfaceSlimeChanceOverride_ = false;
  float lastAutoSurfaceSlimeChance_ = 0.5f;
  int emptyTime_ = 0;
  bool hadPlayersForEmptyTime_ = false;
  std::vector<std::pair<const void *, AdminBroadcastCallback>>
      adminBroadcastListeners_;
  struct PushCandidate {
    Entity *entity = nullptr;
    bool simple = false;
  };
  bool isPotentialClimbableBlock(BlockState state) const noexcept;
  void noteClimbableBlockChange(BlockState oldState,
                                BlockState newState) noexcept;
  void noteChunkClimbableBlocks(const Chunk &chunk) noexcept;
  bool anyClimbableBlockPossible_ = false;
  std::uint64_t climbableBlockRevision_ = 1;
  std::vector<PushCandidate> pushCandidatesScratch_;
  ClockTimeReader clockTimeReader_;
  std::shared_ptr<const bool> aliveToken_ = std::make_shared<bool>(true);
};
} // namespace tuff
