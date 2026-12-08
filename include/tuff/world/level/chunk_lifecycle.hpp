#pragma once
// 异步区块驻留生命周期控制器（`ChunkLifecycleController`）及底层区域存储抽象。
// 承接票据系统（`tickets.hpp`）的加载等级变更，在后台单 I/O 线程完成 Anvil 地形与实体区读取、
// 增量补丁落盘与模板保留，并通过无阻塞 `drain()` 在主线程完成安装与驱逐，避免磁盘 I/O 卡顿主循环。

#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/atomic_journal.hpp"
#include "tuff/world/chunk/chunk_section.hpp"
#include "tuff/world/chunk/region.hpp"
#include "tuff/world/level/engine_types.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/level/tickets.hpp"
#include "tuff/world/levelgen/density_function.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tuff {

namespace worldgen {
class ProtoChunk;
} // namespace worldgen

// 区块在内存中的驻留生命周期状态：
// 驱动异步读取 -> 主线程安装 -> 脏写回磁盘 -> 无需求且干净后安全驱逐的状态转移。
enum class ChunkResidencyState {
  Absent,       // 无需求且未驻留
  Reading,      // 已派发后台读取，等待完成并安装
  Resident,     // 已安装到主线程且当前干净或待保存
  Saving,       // 后台正在写回，完成后再决定继续驻留或进入驱逐
  EvictPending, // 需求已降为非加载态，等待脏数据落盘及驱逐回调确认后释放
  Failed,       // 读取或安装失败
  Missing,      // 磁盘中不存在该区块（未挂载世界生成时停在此状态）
};

enum class ChunkLoadFailure {
  None,
  Missing,
  Unsupported,
  Corrupt,
  Io,
  InstallRejected,
};

enum class StoreReadStatus {
  Found,
  Missing,
  Unsupported,
  Corrupt,
  Io,
};

struct EntityChunkDataResult {
  enum class Status { Empty, NonEmpty, Unsupported, Error, Unavailable };
  Status status = Status::Unavailable;
  std::string detail;
};
using EntityChunkDataProbe =
    std::function<EntityChunkDataResult(const ChunkTicketPos &)>;

struct StoreReadResult {
  StoreReadStatus status = StoreReadStatus::Io;
  std::vector<std::uint8_t> nbt;
  std::string detail;
  // 随成功读取一并移入对应的安装事件；失败或过期读取会随结果自动释放，
  // 从而无需额外维护带外（out-of-band）的逐读取令牌表。
  std::optional<EntityChunkDataResult> entityData;
};

struct StoreWriteResult {
  bool wrote = false;
  bool cleanupPending = false;
  std::string detail;
};

struct AsyncChunkWriteFailure {
  ChunkTicketPos position;
  std::uint64_t version = 0;
  std::string detail;
  std::size_t attempts = 0;
};

// 供后台 worker 使用的原始地形存储边界。一个控制器只拥有一个 I/O worker，
// 因此即使同一 region 内有多个区块同时读写，所有存储方法也严格串行调用；
// 实现不得在外部并发打开静态 region 状态。
class RawChunkStore {
public:
  virtual ~RawChunkStore() = default;
  virtual StoreReadResult readChunk(const ChunkTicketPos &position) = 0;
  virtual StoreWriteResult writeChunk(const ChunkTicketPos &position,
                                      std::span<const std::uint8_t> nbt,
                                      int timestampSeconds) = 0;
  virtual void writeChunkAsync(const ChunkTicketPos &position,
                               std::vector<std::uint8_t> nbt,
                               int timestampSeconds) {
    (void)writeChunk(position, nbt, timestampSeconds);
  }
  virtual bool flushPending() { return true; }
  virtual bool hasFailedWrites() const { return false; }
  virtual std::vector<AsyncChunkWriteFailure> failedWrites() const { return {}; }
  virtual std::size_t retryFailed() { return 0; }
  // 返回 true 表示底层存储内部已按 region/坐标做好线程安全隔离，允许
  // ChunkLifecycleController 与 SerializedChunkStore 多线程并发读写不同坐标/地区。
  virtual bool supportsConcurrentAccess() const noexcept { return false; }
  // 刷盘所有已打开的底层地区文件（通常在关服或显式存档检查点调用）。
  virtual bool syncAll(std::string *errorOut = nullptr) {
    (void)errorOut;
    return true;
  }
};

// 控制器在后台 I/O 线程上执行地形（`region/`）与实体（`entities/`）读写。
class RawEntityStore {
public:
  virtual ~RawEntityStore() = default;
  virtual StoreReadResult readEntities(const ChunkTicketPos &position) = 0;
  virtual StoreWriteResult writeEntities(
      const ChunkTicketPos &position,
      std::span<const std::uint8_t> nbt, int timestampSeconds) = 0;
  virtual bool supportsConcurrentAccess() const noexcept { return false; }
  virtual bool syncAll(std::string *errorOut = nullptr) {
    (void)errorOut;
    return true;
  }
};

class RegionEntityStore final : public RawEntityStore {
public:
  explicit RegionEntityStore(std::filesystem::path entityDirectory);
  ~RegionEntityStore() override;
  StoreReadResult readEntities(const ChunkTicketPos &position) override;
  StoreWriteResult writeEntities(
      const ChunkTicketPos &position,
      std::span<const std::uint8_t> nbt, int timestampSeconds) override;
  bool supportsConcurrentAccess() const noexcept override { return true; }
  bool syncAll(std::string *errorOut = nullptr) override;

private:
  std::filesystem::path entityDirectory_;
  std::unique_ptr<region::RegionFileCache> cache_;
};

class RegionFileStore final : public RawChunkStore {
public:
  explicit RegionFileStore(std::filesystem::path regionDirectory);
  ~RegionFileStore() override;
  StoreReadResult readChunk(const ChunkTicketPos &position) override;
  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> nbt,
                              int timestampSeconds) override;
  bool supportsConcurrentAccess() const noexcept override { return true; }
  bool syncAll(std::string *errorOut = nullptr) override;

private:
  std::filesystem::path regionDirectory_;
  std::unique_ptr<region::RegionFileCache> cache_;
};

// 跨线程协调同一 region 目录的读写：当底层 store 支持并发（RegionFileStore）时，
// 读盘全无锁并发、写盘按区块条带锁并发；对非线程安全的自定义/测试 store 保持全局串行。
class SerializedChunkStore final : public RawChunkStore {
public:
  static constexpr std::size_t kDefaultRetainedChunks = 128;

  explicit SerializedChunkStore(
      std::shared_ptr<RawChunkStore> inner,
      std::size_t retainedChunks = kDefaultRetainedChunks,
      std::size_t maxAutoRetries = 0);
  ~SerializedChunkStore() override;

  StoreReadResult readChunk(const ChunkTicketPos &position) override;
  StoreWriteResult writeChunk(const ChunkTicketPos &position,
                              std::span<const std::uint8_t> nbt,
                              int timestampSeconds) override;
  void writeChunkAsync(const ChunkTicketPos &position,
                       std::vector<std::uint8_t> nbt,
                       int timestampSeconds) override;
  bool flushPending() override;
  bool hasFailedWrites() const override;
  std::vector<AsyncChunkWriteFailure> failedWrites() const override;
  std::size_t retryFailed() override;
  bool supportsConcurrentAccess() const noexcept override;
  bool syncAll(std::string *errorOut = nullptr) override;

  std::size_t latestVersionCountForTest() const;
  std::size_t flushedQueueSizeForTest() const;
  std::size_t cachedEntryCountForTest() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// 将解码后的轻量视图移动给主线程接收方；原始解码出的 NBT 根节点仍由 I/O worker 持有作为保存模板，
// 以便后续落盘时直接在原 NBT 树上打补丁，保留未解析的第三方或高版本标签而不必主线程长期占用内存。
struct LifecycleLoadedChunk {
  ChunkTicketPos position;
  std::uint64_t epoch = 0;
  std::optional<EntityChunkDataResult> entityData;
  std::int32_t chunkX = 0;
  std::int32_t chunkZ = 0;
  std::string statusName;
  std::int64_t inhabitedTime = 0;
  bool isLightOn = false;
  std::vector<terrain::Section> sections;
  std::vector<std::vector<std::int16_t>> postProcessing;
  std::map<HeightmapType, std::vector<std::uint64_t>> heightmaps;
  std::vector<terrain::SavedTick> blockTicks;
  std::vector<terrain::SavedTick> fluidTicks;
  std::vector<terrain::MovingPistonEntity> movingPistons;
  std::vector<nbt::Tag> blockEntities;
  bool hasUnsupportedBlockEntities = false;
  std::string blockEntityError;
  std::vector<entity_codec::EntityRecord> entityRecords;
  bool entitySlotPresent = false;
  std::optional<DecodedPoiChunk> poiData;
  bool poiSlotPresent = false;
  // 由世界生成产出的区块（promoteProtoChunkToLoaded）标记为 true：管理器据此在安装后
  // 把区块纳入待落盘状态，使专用 I/O 线程把这次生成真正写回 Anvil。
  bool generated = false;
  // 为 true 表示该生成区块不向 I/O worker 缓存 NBT 模板，落盘时直接从 WorldChunk
  // 拍摄压缩区段快照并即时编码 Anvil NBT（常驻模板内存 0 B）。
  bool directEncode = false;
  // 生成路径零拷贝晋升：区段（位宽/调色板/计数器/随机刻分桶）与生物群系存储整体
  // move 过来，安装时直接替换 World 区块区段，不再 pack -> unpack 两次重编码。
  // 为空表示仍走通用的 terrain::Section 解码路径（磁盘载入 / getter 需要光照层）。
  std::optional<std::array<BlockSection, kSectionCapacity>> prebuiltSections;
  std::optional<std::array<BiomePalettedContainer, kSectionCapacity>>
      prebuiltBiomes;
  int prebuiltSectionCount = 0;
  int prebuiltMinSectionY = 0;
  // ProtoChunk::postProcessing 展开后的世界坐标。安装后管理器按原版
  // postLoadProtoChunk 语义为这些位置重新调度流体刻（例如特征生成的水源/岩浆源）。
  std::vector<Pos> postProcessingPositions;
  // 仅用于测试夹具的原始实体标签列表；受管在线加载使用 `entityRecords`。
  std::vector<nbt::Tag> entities;
  std::optional<nbt::Tag> structuresTag;
  std::optional<nbt::Tag> blendingDataTag;
  // 与 World::ChunkMap 共享同一 ChunkHolder 的生成期直交入口；存在时安装直接从
  // ProtoChunk 零重扫晋升，不必再经由 PackedBlockStates / heightmaps->prime。
  std::shared_ptr<worldgen::ProtoChunk> generatedProto;

  LifecycleLoadedChunk() = default;
  LifecycleLoadedChunk(LifecycleLoadedChunk &&) = default;
  LifecycleLoadedChunk &operator=(LifecycleLoadedChunk &&) = default;
  LifecycleLoadedChunk(const LifecycleLoadedChunk &) = delete;
  LifecycleLoadedChunk &operator=(const LifecycleLoadedChunk &) = delete;
};

struct ChunkResidentCallbacks {
  // 在主线程/`drain()` 线程中以移动语义传入解码后的区段与计划刻视图。
  // 返回 true 确认安装并将状态由 `Reading` 推进为 `Resident`。
  std::function<bool(LifecycleLoadedChunk &&)> install;
  // 仅当区块已干净（无未保存修改）且仍无加载需求时，在主线程/`drain()` 线程调用。
  // 返回 true 确认移除；返回 false 则保持 `EvictPending` 状态等待后续重试。
  std::function<bool(const ChunkTicketPos &, std::uint64_t epoch)> evict;
  // 磁盘读取返回 Missing 时在主线程调用。返回 true 表示已把该坐标交给世界生成，
  // 条目保持 `Reading` 等待 `completeGeneratedChunk`；返回 false 则按原来的
  // Missing 失败路径处理（没有生成器时行为完全不变）。
  std::function<bool(const ChunkTicketPos &, std::uint64_t epoch,
                     int loadingLevel)>
      requestGeneration;
};

struct ChunkLifecycleStatus {
  ChunkResidencyState state = ChunkResidencyState::Absent;
  ChunkLoadFailure failure = ChunkLoadFailure::None;
  // 驻留代数令牌：同一坐标卸载再重载会递增 `epoch`，用于丢弃在途但已过期的异步读盘结果。
  std::uint64_t epoch = 0;
  int demandLevel = ticket_levels::NoTicketSource;
  bool demand = false;
  // 单调递增的脏版本号与已落盘版本号，确保慢速异步写入回执不会错误清掉较新的内存修改。
  std::uint64_t dirtyVersion = 0;
  std::uint64_t savedDirtyVersion = 0;
  std::string detail;
};

struct ChunkJournalConfig {
  std::filesystem::path worldDir;
  std::filesystem::path regionSubDir = "region";
  std::filesystem::path entitySubDir = "entities";
  std::filesystem::path poiSubDir = "poi";
  bool journalEntities = true;
  bool journalPoi = true;
};

// 供直出存盘路径使用的轻量不可变地形快照：仅携带写时隔离后的紧凑调色板容器、
// 高度图与结构数据，在 I/O worker 线程按需即时编码为 Anvil NBT 后立刻释放，不常驻 NBT 树。
struct DirectChunkTerrainSnapshot {
  ChunkTicketPos position;
  int minSectionY = -4;
  int sectionCount = 24;
  std::int64_t lastUpdate = 0;
  std::int64_t inhabitedTime = 0;
  std::vector<BlockPalettedContainer> blockSections;
  std::vector<BiomePalettedContainer> biomeSections;
  std::vector<std::pair<std::string, std::vector<std::uint64_t>>> heightmaps;
  std::optional<nbt::Tag> structuresTag;
};

// 将 `DirectChunkTerrainSnapshot` 编码为对齐 26.1 Anvil（DataVersion=4786, Status=minecraft:full）
// 的临时 NBT 根节点，供 I/O worker 套用方块实体/计划刻/光照补丁后直接写盘并释放。
nbt::RootTag encodeDirectChunkToNbt(const DirectChunkTerrainSnapshot &snapshot);

// 异步区块生命周期状态机控制器（仅负责加载/保存/驱逐调度；世界生成与刻门控由上层管理器串联）。
// `updateDemand` / `drain` / `status` 均为仅限主线程调用的接口。
class ChunkLifecycleController {
public:
  ChunkLifecycleController(std::filesystem::path regionDirectory,
                           ChunkResidentCallbacks callbacks,
                           int minSectionY = -4,
                           int maxSectionYInclusive = 19);
  ChunkLifecycleController(
      std::shared_ptr<RawChunkStore> store,
      ChunkResidentCallbacks callbacks,
      std::shared_ptr<RawEntityStore> entityStore = {},
      std::shared_ptr<RawChunkStore> poiStore = nullptr,
      int minSectionY = -4,
      int maxSectionYInclusive = 19,
      std::optional<ChunkJournalConfig> journalConfig = std::nullopt);
  ~ChunkLifecycleController();

  ChunkLifecycleController(const ChunkLifecycleController &) = delete;
  ChunkLifecycleController &operator=(const ChunkLifecycleController &) = delete;

  // 接收一条加载等级跟踪结果。等级小于或等于 `FullChunkLevel`（33）时产生数据驻留需求；
  // 高于该等级则释放需求（若已干净则触发驱逐）。
  bool updateDemand(const ChunkTicketPos &position, int loadingLevel);
  bool applyLoadingChanges(std::span<const ChunkLevelChange> changes);

  // 仅推进脏版本号而不立即入队写盘。旧版本号的落盘确认永远无法清除此后新产生的脏标记。
  bool markDirty(const ChunkTicketPos &position, std::uint64_t version);

  struct ChunkTickSaveData {
    std::int64_t snapshotTime = 0;
    terrain::TickListPatch ticks;
  };

  // worker 在下一次写回前将该不可变增量补丁应用到保留的 NBT 模板上。
  // 使用 `shared_ptr` 共享不可变补丁，使失败的重试请求或与新修改合并时无需在重试队列与命令队列间重复拷贝向量。
  using ChunkEditPatch =
      std::shared_ptr<const std::vector<terrain::CompactBlockEdit>>;

  struct ChunkSavePayload {
    ChunkEditPatch edits;
    // `nullopt` 表示保持磁盘上原有的计划刻列表不变；有值时则携带完整的当前方块/流体计划刻列表，
    // 其内部有值但为空的 `optional` 可显式清空对应列表。
    std::optional<ChunkTickSaveData> ticks;
    // 有值表示该区块当前拥有经校验的“仅含移动活塞”方块实体视图（兼容旧调用方）；
    // 传入空向量会显式清空旧的已持久化移动活塞列表。
    std::optional<std::vector<terrain::MovingPistonEntity>> movingPistons;
    // 有值表示该区块的完整方块实体 NBT 列表（包含活塞、容器、比较器与未知方块实体）；
    // 传入空向量会显式清空旧的已持久化 block_entities 列表。
    std::optional<std::vector<nbt::Tag>> blockEntities;
    // `nullopt` 保持实体存储槽位不动；有值（含空列表）则替换实体区域中的 `Entities` 列表。
    std::optional<std::vector<entity_codec::EntityRecord>> entityRecords;
    // `nullopt` 保留现有的 `isLightOn` 与区段光照半字节数组；
    // 有值时原子替换 `isLightOn` 与 `BlockLight`/`SkyLight` 数组。
    std::optional<terrain::ChunkLightPatch> light;
    // `nullopt` 保持 poi 存储槽位不动；有值时将编码后的 poi/r.x.z.mca NBT 写入 poiStore_。
    std::optional<std::vector<std::uint8_t>> poiBytes;
    // 有值时更新地形 NBT 根节点上的 InhabitedTime。
    std::optional<std::int64_t> inhabitedTime;
    // 有值时替换地形 NBT 根节点上的 PostProcessing 列表（未执行则保留原打包坐标，执行后为空列表）。
    std::optional<std::vector<std::vector<std::int16_t>>> postProcessing;
    // 有值时写入/保留地形 NBT 根节点上的 blending_data（对齐 26.1 SerializableChunkData.write）。
    std::optional<worldgen::BlendingData> blendingData;
    // 有值时将驻留区块的 4 张实时高度图写回地形 NBT 的 Heightmaps 复合标签
    // （对齐 26.1 SerializableChunkData.java:378-385），避免增量补丁存盘清空 Heightmaps。
    std::optional<std::vector<std::pair<std::string, std::vector<std::uint64_t>>>>
        heightmaps;
    // 有值时表示本次地形写盘跳过 worker 模板缓存，直接在 I/O 线程从此快照即时编码 Anvil NBT。
    std::shared_ptr<const DirectChunkTerrainSnapshot> directTerrain;
    // 为 false 时表示本次仅刷写附属存储（例如仅 POI 票据变更），跳过地形重编码与写盘。
    bool writeTerrain = true;
  };

  // `snapshotVersion` 精确标识本次请求所对应的快照版本（未必等于当前最新脏版本号）。
  // 若该快照旧于当前驻留代数中最后一次已受理或已成功写入的快照，则请求被拒绝；
  // 写入失败的快照允许以同一版本号重试。
  bool requestSave(const ChunkTicketPos &position,
                   std::uint64_t snapshotVersion,
                   std::vector<terrain::BlockEdit> edits = {});
  bool requestSavePayload(const ChunkTicketPos &position,
                          std::uint64_t snapshotVersion,
                          ChunkSavePayload payload);
  // 移交一次成功解码所得完整 NBT 根节点的所有权。
  // 校验完全完成后 worker 才会替换其保留模板，且仅在请求通过快照版本检查后才会移动该根节点。
  bool requestSaveOwnedRoot(const ChunkTicketPos &position,
                            std::uint64_t snapshotVersion,
                            nbt::RootTag &&root);

  // 世界生成线程（经管理器）在主线程交付一个新生成区块：完整安装载荷与可用于后续
  // 增量存盘的 NBT 模板。控制器校验 epoch/需求后交给 I/O worker 校验并持有模板，
  // 再由 `drain()` 走普通 install 回调。过期结果返回 false 并由调用方丢弃。
  bool completeGeneratedChunk(const ChunkTicketPos &position,
                              std::uint64_t epoch,
                              LifecycleLoadedChunk &&loaded, nbt::RootTag &&root);
  // 无模板直出交接：用于在线世界生成区块，不在 I/O worker 中保留任何 NBT 模板，
  // 后续存盘由调用方通过 `ChunkSavePayload::directTerrain` 即时编码。
  bool completeGeneratedChunkDirect(const ChunkTicketPos &position,
                                    std::uint64_t epoch,
                                    LifecycleLoadedChunk &&loaded);
  // 生成失败：仅在 epoch 仍有效时把条目推进为 Failed 并保留 detail，不自动重试。
  void failGeneratedChunk(const ChunkTicketPos &position, std::uint64_t epoch,
                          std::string detail);

  // 在此前 `evict` 回调拒绝移除后，对单个已处于 `EvictPending` 状态的区块重试驱逐。
  // 采用按坐标直接查找而非全局扫描，且在 `close()` 之后仍可用，使主线程能在 worker 退出后完成收尾清理。
  bool retryEviction(const ChunkTicketPos &position);

  // 非阻塞排空：将已完成的加载/保存事件交给 `install` / `evict` 回调，
  // 并在移交前校验事件的 `epoch` 是否匹配当前主线程代数。
  std::size_t drain();

  std::optional<ChunkLifecycleStatus>
  status(const ChunkTicketPos &position) const;
  bool accepting() const;

  struct MemoryBreakdown {
    std::size_t templateCount = 0;
    std::size_t templateCompressedBytes = 0;
    std::size_t templateOriginalBytes = 0;
    std::size_t entityTemplateCount = 0;
    std::size_t entityTemplateCompressedBytes = 0;
    std::size_t activeEntryCount = 0;
    std::size_t workerLedgerCount = 0;

    std::size_t totalPayloadBytes() const noexcept {
      return templateCompressedBytes + entityTemplateCompressedBytes;
    }
  };

  // 仅用于测试的容器计数校验：确保成功卸载或失效读取不会为历史坐标永久残留映射节点。
  std::size_t activeEntryCountForTest() const;
  std::size_t workerLedgerCountForTest();
  std::size_t templateCountForTest();
  MemoryBreakdown memoryBreakdownForTest();
  std::size_t ioWorkerCountForTest() const;

  // 停止接收新请求，排空已受理的后台命令后等待 I/O worker 线程退出，并对底层存储执行 syncAll。
  // 正常主循环运行期间绝不阻塞等待磁盘。返回 true 表示所有底层存储均刷盘成功。
  bool close(std::string *syncErrorOut = nullptr);
  std::string lastSyncError() const;

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace tuff
