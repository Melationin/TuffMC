#pragma once
// 世界存档、元数据、游戏规则、世界时钟、持久化加载票以及 Anvil 世界导入接口。
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/level/tickets.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tuff/core/hash.hpp"
#include "tuff/world/chunk/atomic_journal.hpp"
#include "tuff/world/level/saved_data.hpp"
namespace tuff {
class WorldBorder;
// 用于在磁盘存档 / Litematica 投影与引擎内部计划刻队列之间传递单条延迟刻记录。
struct SavedTickData {
  Pos pos;
  std::string type;
  int delay{}, priority{};
  bool fluid{};
  // Litematica 会把原始的 ScheduledTick.subTickOrder 记录为 SubTick；
  // 原版区块存档格式不会记录该值，而是在加载时按已保存列表顺序重建为 -N..-1（LevelChunkTicks.unpack）。
  // 缺失表示“使用原版按区块重建的序列”，存在表示“保留投影自带的子刻顺序”，
  // 从而避免两种排序规则混用（见 LitematicaSchematic.java:1498,2834）。
  std::optional<std::int64_t> subTick;
};
#include "tuff/world/level/world_game_rules.hpp"

// 表示单个世界时钟的运行时状态（总刻数、子刻小数进度、倍率与暂停标志）。
struct WorldClockState {
  std::int64_t totalTicks = 0;
  float partialTick = 0.0f;
  float rate = 1.0f;
  bool paused = false;
};
enum class BuiltinWorldClock : std::uint8_t { Overworld, TheEnd };
// 对应原版 ClockTimeMarker（用于睡眠跳过夜晚时的 minecraft:wake_up_from_sleep 判定）。
struct ClockTimeMarkerSpec {
  int ticks = 0;
  std::optional<int> periodTicks;
};
// 对应原版 ServerClockManager 内核及 26.1 版本 data/minecraft/world_clocks.dat SavedData 中已支持的部分。
// 存在原因：26.1 将时间系统从单纯的 gameTime 拆分为独立时钟，且存档中可能带有未知的自定义时钟或扩展字段；
// 本类内部保留完整 NBT 文档，修改已支持时钟时绝不丢弃未识别的顶层数据、时钟条目与字段。
class WorldClocks : public SavedData {
public:
  WorldClocks();
  // 文件不存在时返回默认时钟；缺失 DataVersion 默认按 1343 升级；
  // 文件畸形或未来 DataVersion 时抛 `nbt::Error`。
  static WorldClocks load(const std::filesystem::path &path);
  // 对齐 Java 26.1 `SavedDataStorage.computeIfAbsent` / `readSavedData`：
  // 缺失、损坏或解析失败时记录错误日志并回退默认时钟，不中断世界加载。
  static WorldClocks loadOrDefault(const std::filesystem::path &path,
                                   std::string *outError = nullptr);
  static std::string_view builtinClockId(BuiltinWorldClock clock) noexcept;

  const WorldClockState &state(BuiltinWorldClock clock) const;
  const WorldClockState *findClock(std::string_view clockId) const noexcept;
  bool hasClock(std::string_view clockId) const noexcept {
    return findClock(clockId) != nullptr;
  }
  const std::map<std::string, WorldClockState, std::less<>> &
  clocks() const noexcept {
    return clocks_;
  }
  // 注册一个尚未存在的自定义时钟（不标记 dirty，供维度加载期登记默认时钟使用）。
  void ensureClock(std::string_view clockId,
                   const WorldClockState &initialState = {});

  // 注册或清除时钟对应的 `minecraft:wake_up_from_sleep` 时间标记（默认仅内置 Overworld 持有 {0, 24000}）。
  void registerWakeUpMarker(std::string_view clockId,
                            ClockTimeMarkerSpec marker = {0, 24000});
  void clearWakeUpMarker(std::string_view clockId);
  bool hasWakeUpMarker(std::string_view clockId) const noexcept {
    return findWakeUpMarker(clockId) != nullptr;
  }
  const ClockTimeMarkerSpec *
  findWakeUpMarker(std::string_view clockId) const noexcept;

  // 仅当请求的状态与当前状态存在差异时返回 true 并标记脏状态；随后在 saveIfDirty 成功时写盘。
  bool setClock(BuiltinWorldClock clock, const WorldClockState &state);
  bool setClock(std::string_view clockId, const WorldClockState &state);
  // 仅当目标时钟存在且注册了 `minecraft:wake_up_from_sleep` 标记时推进时钟并清零 partialTick；
  // 未注册该标记的时钟保持不变并返回 false（对齐 26.1 ServerClockManager.moveToTimeMarker）。
  bool skipToWakeUpFromSleep(BuiltinWorldClock clock = BuiltinWorldClock::Overworld);
  bool skipToWakeUpFromSleep(std::string_view clockId);
  // 遵循原版推进顺序：MinecraftServer.tickChildren 仅在 tick-rate 管理器正常运行（runsNormally）时
  // 调用 clocks.tick，再由 ServerClockManager.tick 结合 advanceTime 规则决定是否推进时钟。
  void tick(bool runsNormally, bool advanceTime);
  // `dirty()` 与 `saveIfDirty(path)` 均继承自 `SavedData`：
  // 返回 false 表示磁盘原有字节未被触动；写入成功后会清除 dirty 标志；
  // 若发生 I/O 或编码错误则抛出异常并保持 dirty 状态。
  void loadFromDocument(const nbt::RootTag &root) override;
  void saveToDocument(nbt::RootTag &document) const override;
private:
  std::map<std::string, WorldClockState, std::less<>> clocks_;
  std::map<std::string, ClockTimeMarkerSpec, std::less<>> wakeUpMarkers_;
};

// 聚合跨维度共享的世界级元数据，供多维度运行时初始化、/time 控制与存档回写共享。
struct WorldMetadata {
  std::int64_t gameTime = 0;
  std::int64_t seed = 0;
  Difficulty difficulty = Difficulty::Normal;
  bool difficultyLocked = false;
  Pos spawnPos{0, 64, 0};
  std::string spawnDimension = "minecraft:overworld";
  float spawnYaw = 0.0f;
  float spawnPitch = 0.0f;
  int clearWeatherTime = 0;
  int rainTime = 0;
  int thunderTime = 0;
  bool raining = false;
  bool thundering = false;
  WorldGameRules gameRules;
  WorldClocks worldClocks;
  std::optional<nbt::Tag> dragonFight;
  std::optional<nbt::Tag> worldBorder;
  std::vector<DimensionStem> dimensions;
  // 已解析的 level.dat 根节点始终作为唯一的可写元数据模板（以保留未建模的原版字段）；
  // 读取路径在返回前会校验 DataVersion 与 Data.Time。
  nbt::RootTag levelRoot;
  // 读取元数据期间是否回退到了 `level.dat_old`（以及是否已写回恢复 `level.dat`）。
  bool usedLevelDatOld = false;
  bool restoredLevelDatFromOld = false;

  const DimensionStem *findDimension(std::string_view id) const;
};
// 加载为只读操作。setWorldMetadataTime 会原地修改 levelRoot 中的 Time；
// saveWorldMetadata 通过“临时 gzip 文件 + 重命名”写入，若原文件存在则保留为 level.dat_old，
// 任何失败都不会破坏现有的 level.dat。
void setWorldMetadataTime(WorldMetadata &metadata, std::int64_t gameTime);
void setWorldMetadataDifficulty(WorldMetadata &metadata, Difficulty difficulty);
void setWorldMetadataSpawn(WorldMetadata &metadata, Pos pos,
                           std::string_view dimensionId = "minecraft:overworld",
                           std::optional<float> yaw = std::nullopt,
                           std::optional<float> pitch = std::nullopt);
void setWorldMetadataWeather(WorldMetadata &metadata, int clearWeatherTime,
                             int rainTime, int thunderTime, bool raining,
                             bool thundering);
void setWorldMetadataDragonFight(WorldMetadata &metadata,
                                 const nbt::Tag &dragonFight);
void setWorldMetadataWorldBorder(WorldMetadata &metadata,
                                 const WorldBorder &border);
void saveWorldMetadata(const std::filesystem::path &worldDir,
                       const WorldMetadata &metadata);
// 若世界目录尚未包含 `level.dat`，初始化一份最小可用的 26.1 存档目录
//（写入 `level.dat`、`data/minecraft/world_gen_settings.dat` 与各维度 `region/` 目录）。
// 返回 true 表示新建，false 表示 `level.dat` 已存在（不覆盖已有存档）。
bool ensureWorldDirectory(const std::filesystem::path &worldDir,
                          std::int64_t seed);
// 对齐原版 26.1 `BiomeManager.obfuscateSeed`：对小端 64 位种子做 SHA-256 后取前 8 字节（小端）发给客户端。
std::int64_t obfuscateSeed(std::int64_t seed) noexcept;
// 加载票数据文件路径固定为：<所选维度根目录>/data/minecraft/chunk_tickets.dat。
std::filesystem::path ticketDataPath(const std::filesystem::path &regionDirectory);
// 表示持久化在 chunk_tickets.dat 中的单条区块加载票（如 forced、portal），用于重启后恢复常加载需求。
struct PersistentTicketRecord {
  std::int32_t x = 0, z = 0;
  std::string type;
  std::int32_t level = 0;
  std::int64_t ticksLeft = 0;
};
// 文件缺失时返回空列表；若外层 SavedData 封包畸形或包含不支持的加载票类型，
// 则必须报错并在启动流程安装任何加载需求之前拒绝加载。
std::vector<PersistentTicketRecord>
loadPersistentTickets(const std::filesystem::path &path);
// 当文件不存在且列表为空时调用方可跳过写入，避免产生多余空文件。
// 写入时使用严格的 26.1 SavedDataStorage gzip 封包格式，并仅替换该目标文件。
void savePersistentTickets(const std::filesystem::path &path,
                           std::span<const PersistentTicketRecord> tickets);
// 离线整世界加载快照，用于测试夹具或中小规模存档经由 importWorld 一次性导入 World。
struct LoadedWorld {
  std::int64_t gameTime{};
  int minY = -64, maxY = 320;
  std::map<Pos, BlockState> blocks;
  std::vector<std::pair<int, int>> chunks;
  std::vector<SavedTickData> ticks;
  std::vector<nbt::Tag> blockEntities;
  std::vector<nbt::Tag> entities;
  phmap::flat_hash_map<std::uint64_t, PersistedChunkLight, ChunkKeyHash>
      persistedLights;
  std::int64_t seed = 0;
};
// 26.1 命名空间化的主世界路径（dimensions/minecraft/overworld/region）优先于旧版 world/region。
std::filesystem::path defaultRegionDirectory(const std::filesystem::path &worldDir);
// regionDir 为所选维度的 region 目录；读取其同级 entities 目录时不会触发额外地形区块生成或加载。
// worldDir 包含 level.dat（缺失或损坏时自动回退 level.dat_old）及命名空间化的
// data/minecraft 持久化数据。默认保持严格只读；当 restoreLevelDatFromOld=true 且
// 触发了 level.dat_old 回退时，会安全恢复 level.dat（将损坏的 level.dat 移至
// level.dat_corrupted_<timestamp>）。不扫描地形区块。
WorldMetadata loadWorldMetadata(const std::filesystem::path &worldDir,
                                bool restoreLevelDatFromOld = false);
// 按 level.dat 中启用的顺序（从低优先级到高优先级）解析文件数据包路径，供方块标签等数据叠加加载。
struct WorldDataPackSelection {
  std::vector<std::filesystem::path> paths;
  std::vector<std::string> diagnostics;
};
WorldDataPackSelection selectWorldDataPacks(const std::filesystem::path &worldDir,
                                            const nbt::RootTag &levelRoot);
// 26.1 命名空间 game_rules SavedData 的固定路径：<worldDir>/data/minecraft/game_rules.dat
//（对齐 `LevelDatToSavedDataFileFix` 抽取出的 `FileRelation.DATA.forFile("minecraft/game_rules.dat")`）。
std::filesystem::path gameRulesPath(const std::filesystem::path &worldDir);

struct ScheduledEventEntry {
  std::string name;
  std::int64_t triggerTime = 0;
  std::string callbackType = "minecraft:function"; // "minecraft:function" or "minecraft:function_tag"
  std::string callbackId;
};

// Java 26.1 `data/minecraft/scheduled_events.dat` (TimerQueue SavedData codec).
bool loadScheduledEventsFile(const std::filesystem::path &worldDir,
                             std::vector<ScheduledEventEntry> &out,
                             std::string *errorOut = nullptr);
bool saveScheduledEventsFile(const std::filesystem::path &worldDir,
                             const std::vector<ScheduledEventEntry> &entries,
                             std::string *errorOut = nullptr);
// 仅读取已存在的 26.1 命名空间 game_rules SavedData（game_rules.dat）。
// 文件缺失时返回原版默认值；文件存在但格式畸形时报错。
WorldGameRules loadWorldGameRules(const std::filesystem::path &path);
// 旧存档兼容读取：把 `level.dat` 内联规则（`Data.game_rules`，或 filefix 之前的
// `Data.GameRules`）按 `GameRuleRegistryFix` 的语义映射到 26.1 键名。
// 未建模的规则键一律忽略（TODO: 随规则实现逐条补齐），已建模键取值非法时报错。
WorldGameRules loadWorldGameRulesFromLevel(const nbt::RootTag &levelRoot);
// 文件存在时读取该文件；缺失时回退到 `legacyLevelRoot` 的内联规则；两者都没有则用默认值。
// 这正是 `LevelDatToSavedDataFileFix` 的只读等价路径。
WorldGameRules loadWorldGameRules(const std::filesystem::path &path,
                                  const nbt::RootTag &legacyLevelRoot);
// 写回 `game_rules.dat`：保留文件中所有未建模的规则键与 SavedData 顶层未知字段，
// 只覆盖已建模规则的取值；文件不存在时按 26.1 默认封包（DataVersion 4786）新建。
// 与 saveWorldMetadata 相同，采用“同目录独占临时文件 + 重命名”替换，失败不破坏原文件。
void saveWorldGameRules(const std::filesystem::path &worldDir,
                        const WorldGameRules &rules);
// 控制 Anvil 世界导入时的垂直范围、非完整区块策略及区块坐标过滤条件。
struct AnvilLoadOptions {
  int minY = -64;
  int maxY = 320;
  // 默认 false：遇到非 "minecraft:full" 状态的 proto-chunk 时抛出 nbt::Error，提醒调用方区块尚未生成完整。
  // 设为 true（通过 --skip-non-full-chunks）可跳过边界处部分生成的区块，直到边界 proto-chunk 加载实现完成。
  // TODO: 直接加载非 full 状态的边界 proto-chunk，而非仅跳过它们。
  bool skipNonFullChunks = false;
  std::function<bool(int, int)> chunkFilter{};
};
// 记录流式导入 Anvil 世界后的统计信息，便于日志输出与测试断言。
struct AnvilWorldImportSummary {
  std::vector<std::pair<int, int>> loadedChunks;
  std::size_t skippedNonFullChunks = 0;
  std::size_t loadedBlockTicks = 0;
  std::size_t loadedFluidTicks = 0;
  std::size_t loadedBlockEntities = 0;
  std::size_t loadedEntities = 0;
};
LoadedWorld loadAnvilWorld(const std::filesystem::path &worldDir,
                           const std::filesystem::path &regionDir,
                           const AnvilLoadOptions &options);
LoadedWorld loadAnvilWorld(const std::filesystem::path &worldDir,
                           const std::filesystem::path &regionDir,
                           int minY = -64, int maxY = 320);
// 直接将解码后的 Anvil 区段流式写入 `world`，不在内存中构建中间产物 LoadedWorld::blocks std::map；
// 专门面向包含数千个区块的大型存档，避免巨额峰值内存与红黑树构造开销。
AnvilWorldImportSummary
loadAnvilWorldInto(const std::filesystem::path &worldDir,
                   const std::filesystem::path &regionDir, World &world,
                   const AnvilLoadOptions &options = {});
// 将离线加载的 LoadedWorld 快照批量写入运行中的 World 实例。
void importWorld(const LoadedWorld &input, World &world);

// 跨 Region 与元数据崩溃原子性批量刷盘载荷（供 tuff_txn.wal / tuff_txn.commit 两阶段提交）。
struct AtomicWorldSaveBatch {
  std::optional<WorldMetadata> metadata;
  std::optional<WorldClocks> clocks;
  std::optional<std::vector<PersistentTicketRecord>> persistentTickets;
  std::vector<AtomicJournalFileEntry> extraFiles;
  std::vector<AtomicJournalChunkEntry> chunkWrites;
};

// 将多 region 区块/实体/POI 与 level.dat / world_clocks.dat / chunk_tickets.dat 等元数据
// 捆绑写入单个 CRC32 校验事务日志（tuff_txn.wal + tuff_txn.commit）并完成两阶段提交。
bool commitWorldSaveBatchAtomic(
    const std::filesystem::path &worldDir, const AtomicWorldSaveBatch &batch,
    const AtomicJournalCommitOptions &options = {});

// 启动期事务恢复：丢弃未提交的残缺 .wal，或校验 CRC32 并重放已提交但未完成 Apply 的事务；
// 若已提交日志 CRC32 损坏则显式抛 AtomicJournalError，绝不静默覆盖 region 文件。
AtomicJournalRecoveryReport
recoverWorldStorage(const std::filesystem::path &worldDir);
} // namespace tuff
