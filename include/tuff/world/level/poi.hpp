#pragma once
// 按维度维护的兴趣点（POI, Point of Interest）存储、紧凑区段索引与 Anvil poi/r.x.z.mca 编解码。
// 存在原因：下界传送门搜索、村民工作站/床/钟认领与蜂巢/避雷针定位都需要高频空间查询；
// 单独按 16x16x16 分区维护类型位掩码并支持同心环欧氏距离剪枝，可避免遍历全部方块。

#include "tuff/world/block/block.hpp"
#include "tuff/core/flat_hash_map.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tuff {

// 对齐原版 26.1 net.minecraft.world.entity.ai.village.poi.PoiTypes（共 21 种有效类型）。
enum class PoiTypeId : std::uint8_t {
  None = 0,
  Armorer = 1,
  Butcher = 2,
  Cartographer = 3,
  Cleric = 4,
  Farmer = 5,
  Fisherman = 6,
  Fletcher = 7,
  Leatherworker = 8,
  Librarian = 9,
  Mason = 10,
  Shepherd = 11,
  Toolsmith = 12,
  Weaponsmith = 13,
  Home = 14,
  Meeting = 15,
  Beehive = 16,
  BeeNest = 17,
  NetherPortal = 18,
  Lodestone = 19,
  LightningRod = 20,
  TestInstance = 21,
};

inline constexpr std::size_t kPoiTypeCount = 21;
// 对齐原版 26.1 最大合法维度高度 4064 格（254 段），按 4×64 位掩码上限 256 段（4096 格）。
inline constexpr std::size_t kPoiMaxSections = 256;
inline constexpr std::size_t kPoiSectionCapacity = kPoiMaxSections;
inline constexpr std::size_t kPoiMaskWords = (kPoiMaxSections + 63u) / 64u;

// 固定 256 位按字分片区段掩码，支持任意合法维度高度（>384 格，最高 4096 格）零堆分配扫描。
struct PoiSectionBitset {
  std::array<std::uint64_t, kPoiMaskWords> words{};

  constexpr bool test(int index) const noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= kPoiMaxSections)
      return false;
    const auto u = static_cast<std::size_t>(index);
    return (words[u >> 6u] & (std::uint64_t{1} << (u & 63u))) != 0;
  }
  constexpr void set(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= kPoiMaxSections)
      return;
    const auto u = static_cast<std::size_t>(index);
    words[u >> 6u] |= (std::uint64_t{1} << (u & 63u));
  }
  constexpr void reset(int index) noexcept {
    if (index < 0 || static_cast<std::size_t>(index) >= kPoiMaxSections)
      return;
    const auto u = static_cast<std::size_t>(index);
    words[u >> 6u] &= ~(std::uint64_t{1} << (u & 63u));
  }
  constexpr bool any() const noexcept {
    std::uint64_t acc = 0;
    for (std::size_t w = 0; w < kPoiMaskWords; ++w)
      acc |= words[w];
    return acc != 0;
  }
  constexpr bool none() const noexcept { return !any(); }
  constexpr void operator|=(const PoiSectionBitset &other) noexcept {
    for (std::size_t w = 0; w < kPoiMaskWords; ++w)
      words[w] |= other.words[w];
  }
  template <typename Fn> void forEachSetBit(Fn &&fn) const {
    for (std::size_t w = 0; w < kPoiMaskWords; ++w) {
      std::uint64_t bits = words[w];
      const int base = static_cast<int>(w * 64u);
      while (bits != 0) {
        const int bit = std::countr_zero(bits);
        bits &= bits - 1u;
        fn(base + bit);
      }
    }
  }
};

// 将 PoiTypeId 转为 32 位位掩码，以便在区段和区块列级别用按位与 O(1) 筛选类型。
constexpr std::uint32_t poiTypeMask(PoiTypeId id) noexcept {
  const unsigned index = static_cast<unsigned>(id);
  return (index >= 1u && index <= kPoiTypeCount)
             ? (std::uint32_t{1} << (index - 1u))
             : 0u;
}

inline constexpr std::uint32_t kAcquirableJobSitePoiMask =
    poiTypeMask(PoiTypeId::Armorer) | poiTypeMask(PoiTypeId::Butcher) |
    poiTypeMask(PoiTypeId::Cartographer) | poiTypeMask(PoiTypeId::Cleric) |
    poiTypeMask(PoiTypeId::Farmer) | poiTypeMask(PoiTypeId::Fisherman) |
    poiTypeMask(PoiTypeId::Fletcher) | poiTypeMask(PoiTypeId::Leatherworker) |
    poiTypeMask(PoiTypeId::Librarian) | poiTypeMask(PoiTypeId::Mason) |
    poiTypeMask(PoiTypeId::Shepherd) | poiTypeMask(PoiTypeId::Toolsmith) |
    poiTypeMask(PoiTypeId::Weaponsmith);

inline constexpr std::uint32_t kVillagePoiMask =
    kAcquirableJobSitePoiMask | poiTypeMask(PoiTypeId::Home) |
    poiTypeMask(PoiTypeId::Meeting);

inline constexpr std::uint32_t kBeeHomePoiMask =
    poiTypeMask(PoiTypeId::Beehive) | poiTypeMask(PoiTypeId::BeeNest);

inline constexpr std::uint32_t kAllPoiMask =
    (std::uint32_t{1} << kPoiTypeCount) - 1u;

// 原版 PoiType 元数据：注册名、最大可认领票数（maxTickets）与有效范围（validRange）。
struct PoiTypeSpec {
  PoiTypeId id = PoiTypeId::None;
  std::string_view name;
  std::uint8_t maxTickets = 0;
  std::uint8_t validRange = 0;
};

struct PoiPos {
  int x = 0;
  int y = 0;
  int z = 0;
  auto operator<=>(const PoiPos &) const = default;
};

// 查询占用状态过滤条件（有空余票据 / 已被占用 / 任意）。
enum class PoiOccupancy : std::uint8_t {
  HasSpace = 0,
  IsOccupied = 1,
  Any = 2,
};

struct PoiMatch {
  PoiPos pos;
  PoiTypeId type = PoiTypeId::None;
  std::uint8_t freeTickets = 0;
};

// 对齐 PoiSection 的 4 字节紧凑 POI 记录，减少缓存占用。
// 位 [0..11]  ：局部单元坐标 (localY << 8) | (localZ << 4) | localX  (0..4095)
// 位 [12..16] ：PoiTypeId (1..21)
// 位 [17..22] ：freeTickets (0..63)
struct PackedPoiEntry {
  std::uint32_t word = 0;

  static constexpr PackedPoiEntry make(std::uint16_t localPos, PoiTypeId type,
                                       std::uint8_t freeTickets) noexcept {
    return PackedPoiEntry{
        (static_cast<std::uint32_t>(localPos) & 0xFFFu) |
        ((static_cast<std::uint32_t>(type) & 0x1Fu) << 12u) |
        ((static_cast<std::uint32_t>(freeTickets) & 0x3Fu) << 17u)};
  }

  constexpr std::uint16_t localPos() const noexcept {
    return static_cast<std::uint16_t>(word & 0xFFFu);
  }
  constexpr PoiTypeId type() const noexcept {
    return static_cast<PoiTypeId>((word >> 12u) & 0x1Fu);
  }
  constexpr std::uint8_t freeTickets() const noexcept {
    return static_cast<std::uint8_t>((word >> 17u) & 0x3Fu);
  }
  constexpr void setFreeTickets(std::uint8_t value) noexcept {
    word = (word & ~(std::uint32_t{0x3Fu} << 17u)) |
           ((static_cast<std::uint32_t>(value) & 0x3Fu) << 17u);
  }
};
static_assert(sizeof(PackedPoiEntry) == 4);

namespace detail {
extern const std::uint8_t *gPoiStateData;
extern std::uint32_t gPoiStateCount;
void initPoiStateTable();
} // namespace detail

const PoiTypeSpec &poiTypeSpec(PoiTypeId id);
PoiTypeId poiTypeFromName(std::string_view name);
// 确保 BlockState::Id -> PoiTypeId 全局查找表已初始化。
void ensurePoiStateTable();

inline PoiTypeId poiTypeForState(BlockState::Id stateId) {
  if (detail::gPoiStateCount == 0)
    detail::initPoiStateTable();
  if (stateId >= detail::gPoiStateCount)
    return PoiTypeId::None;
  return static_cast<PoiTypeId>(detail::gPoiStateData[stateId]);
}

inline PoiTypeId poiTypeForState(const BlockState &state) {
  return poiTypeForState(state.id());
}

// 在 PoiStorage 构造确保静态表已建立后使用的快速内联查找，省略懒加载分支。
inline PoiTypeId fastPoiTypeForState(BlockState::Id stateId) noexcept {
  return (stateId < detail::gPoiStateCount)
             ? static_cast<PoiTypeId>(detail::gPoiStateData[stateId])
             : PoiTypeId::None;
}

// 快速判断区块区段调色板中是否含任何 POI 方块，用于在地形对账时整段短路跳过无 POI 区段。
bool paletteHasAnyPoi(std::span<const BlockState::Id> palette) noexcept;

// 针对局部坐标键与区块 64 位键的混合哈希器，避免连续坐标在开放寻址表中产生聚集冲突。
struct Uint16Hash {
  std::uint64_t operator()(std::uint16_t value) const noexcept {
    std::uint64_t h = static_cast<std::uint64_t>(value) * 0x9E3779B97F4A7C15ULL;
    return h ^ (h >> 32);
  }
};

struct ChunkKeyHash {
  std::uint64_t operator()(std::uint64_t key) const noexcept {
    key += 0x9E3779B97F4A7C15ULL;
    key = (key ^ (key >> 30)) * 0xBF58476D1CE4E5B9ULL;
    key = (key ^ (key >> 27)) * 0x94D049BB133111EBULL;
    return key ^ (key >> 31);
  }
};

// 单个 16x16x16 区段内的 POI 容器。
// 存在原因：多数区段 POI 极少，低于 kLinearScanLimit 时直接线性扫描紧凑数组即可；
// 稠密区段则启用 indexByLocal 哈希表维持 O(1) 查找，并通过 typeMask 加速过滤。
struct PoiSection {
  static constexpr std::size_t kLinearScanLimit = 32;

  bool valid = false;
  std::uint32_t typeMask = 0;
  std::array<std::uint16_t, kPoiTypeCount> typeCounts{};
  std::vector<PackedPoiEntry> entries;
  FlatHashMap<std::uint16_t, std::uint16_t, Uint16Hash> indexByLocal;

  bool empty() const noexcept { return entries.empty(); }
  bool matchesType(std::uint32_t queryMask) const noexcept {
    return (typeMask & queryMask) != 0;
  }

  std::optional<std::size_t> findIndex(std::uint16_t localPos) const noexcept;
  bool add(std::uint16_t localPos, PoiTypeId type, std::uint8_t freeTickets,
           bool *replacedMismatch = nullptr);
  bool remove(std::uint16_t localPos, PoiTypeId *removedType = nullptr);
  void clear() noexcept;

  static bool matchesOccupancy(PackedPoiEntry entry,
                               PoiOccupancy occupancy) noexcept;
};

// 单个区块列的 POI 容器，通过列级与按类型的按字分片区段位掩码，让空间搜索在任意合法高度（最高 4096 格）下快速跳过无关高度层。
struct PoiChunkColumn {
  PoiSectionBitset validMask{};
  PoiSectionBitset nonEmptyMask{};
  std::uint32_t typeMask = 0;
  std::array<PoiSectionBitset, kPoiTypeCount> sectionMasksByType{};
  std::vector<std::unique_ptr<PoiSection>> sections;
  bool dirty = false;
  std::uint64_t revision = 0;

  PoiSection *sectionAt(int sectionIndex) noexcept {
    if (sectionIndex < 0 ||
        static_cast<std::size_t>(sectionIndex) >= sections.size())
      return nullptr;
    return sections[static_cast<std::size_t>(sectionIndex)].get();
  }
  const PoiSection *sectionAt(int sectionIndex) const noexcept {
    if (sectionIndex < 0 ||
        static_cast<std::size_t>(sectionIndex) >= sections.size())
      return nullptr;
    return sections[static_cast<std::size_t>(sectionIndex)].get();
  }
  void ensureSectionCapacity(int sectionCount) {
    if (sectionCount > 0 &&
        sections.size() < static_cast<std::size_t>(sectionCount)) {
      sections.resize(static_cast<std::size_t>(sectionCount));
    }
  }

  PoiSectionBitset
  candidateSectionMask(std::uint32_t queryTypeMask) const noexcept;
  bool hasCandidateSection(std::uint32_t queryTypeMask,
                           int sectionIndex) const noexcept;
  // 低 32 段兼容视图（仅覆盖 sectionIndex < 32；高维度请使用 candidateSectionMask / hasCandidateSection）。
  std::uint32_t candidateSections(std::uint32_t queryTypeMask) const noexcept;
};

struct DecodedPoiSection {
  int sectionY = 0;
  bool valid = false;
  std::vector<PackedPoiEntry> entries;
};

struct DecodedPoiChunk {
  enum class Status { Ok, Missing, Unsupported, Corrupt };
  Status status = Status::Corrupt;
  std::string detail;
  int dataVersion = 4786;
  int sourceDataVersion = 4786;
  bool upgraded = false;
  std::vector<DecodedPoiSection> sections;
};

// 原版 26.1 Anvil poi/r.x.z.mca 区块编解码与地区文件读写接口（DataVersion 4786）。
DecodedPoiChunk decodePoiChunk(std::span<const std::uint8_t> nbtBytes,
                               int minSectionY, int maxSectionYInclusive);
std::vector<std::uint8_t> encodePoiChunk(int chunkX, int chunkZ, int minSectionY,
                                         int sectionCount,
                                         const PoiChunkColumn &column);
DecodedPoiChunk loadPoiChunkFromRegion(const std::filesystem::path &poiDir,
                                       int chunkX, int chunkZ, int minSectionY,
                                       int maxSectionYInclusive);
void savePoiChunkToRegion(const std::filesystem::path &poiDir, int chunkX,
                          int chunkZ, int minSectionY, int sectionCount,
                          const PoiChunkColumn &column);

// 按维度维护的兴趣点存储，具备按类型的区段位掩码、同心环 L2 空间查询与村庄区段 0..6 DistanceTracker 能力。
class PoiStorage {
public:
  using PosFilter = std::function<bool(PoiPos)>;
  using PortalFilter = std::function<bool(const PoiMatch &)>;

  PoiStorage(int minY = -64, int maxY = 320);

  int minY() const noexcept { return minY_; }
  int maxY() const noexcept { return maxY_; }
  int sectionCount() const noexcept { return sectionCount_; }
  int minSectionY() const noexcept { return minY_ >> 4; }
  std::size_t chunkCount() const noexcept { return columns_.size(); }

  // 单点增删与方块变更增量维护
  bool add(PoiPos pos, PoiTypeId type);
  bool addWithTickets(PoiPos pos, PoiTypeId type, std::uint8_t freeTickets);
  bool remove(PoiPos pos);
  void onBlockStateChange(PoiPos pos, BlockState::Id oldStateId,
                          BlockState::Id newStateId);

  // 对齐原版 checkConsistencyWithBlocks 的区段一致性核对原语，sectionIndex 范围为 [0..sectionCount)。
  bool isSectionValid(int chunkX, int chunkZ, int sectionIndex) const noexcept;
  void markSectionValidEmpty(int chunkX, int chunkZ, int sectionIndex);
  // 根据地形方块扫描结果替换或对账区段内的条目。
  // 当该区段此前从磁盘以 Valid=0 加载时，对 (localPos, type) 完全一致的既有条目保留其 freeTickets。
  void reconcileSectionFromScan(int chunkX, int chunkZ, int sectionIndex,
                                std::span<const std::pair<std::uint16_t, PoiTypeId>> found,
                                bool markDirtyOnChange = true);
  // 在执行地形一致性校验前，先应用从 poi/r.x.z.mca 解码出的记录。
  void applyDecodedChunk(int chunkX, int chunkZ,
                         const DecodedPoiChunk &decoded);

  void removeChunk(int chunkX, int chunkZ);
  void clear();

  // 票据占用与认领管理
  bool exists(PoiPos pos, std::uint32_t typeMask = kAllPoiMask) const noexcept;
  bool existsAtPosition(PoiTypeId type, PoiPos pos) const noexcept;
  PoiTypeId getType(PoiPos pos) const noexcept;
  std::uint8_t freeTickets(PoiPos pos) const noexcept;
  bool acquireTicket(PoiPos pos);
  bool releaseTicket(PoiPos pos);
  std::optional<PoiPos> take(PoiPos center, int radius, std::uint32_t typeMask,
                             const std::function<bool(PoiTypeId, PoiPos)> &filter = {});

  // 用于 poi/r.x.z.mca 持久化的脏区块追踪与按需磁盘加载/刷写（对齐 26.1 SectionStorage）。
  using DirtyObserver = std::function<void(int chunkX, int chunkZ)>;
  using ChunkLoader = std::function<DecodedPoiChunk(int chunkX, int chunkZ)>;
  using ChunkSaver = std::function<bool(int chunkX, int chunkZ,
                                        std::span<const std::uint8_t> nbtBytes)>;
  void setDirtyObserver(DirtyObserver observer) {
    dirtyObserver_ = std::move(observer);
  }
  void setChunkLoader(ChunkLoader loader) {
    chunkLoader_ = std::move(loader);
    diskLoadedChunks_.clear();
  }
  void setChunkSaver(ChunkSaver saver) { chunkSaver_ = std::move(saver); }
  bool hasPersistenceBackend() const noexcept {
    return static_cast<bool>(chunkLoader_) || static_cast<bool>(chunkSaver_);
  }
  bool flushChunk(int chunkX, int chunkZ);
  std::size_t flushDirty();
  bool hasDirtyChunks() const noexcept;
  std::vector<std::pair<int, int>> dirtyChunks() const;
  void clearChunkDirty(int chunkX, int chunkZ) noexcept;
  const PoiChunkColumn *findColumn(int chunkX, int chunkZ) const noexcept;

  // 空间查询接口
  void collectInChunk(int chunkX, int chunkZ, std::uint32_t typeMask,
                      PoiOccupancy occupancy, std::vector<PoiMatch> &out) const;
  void collectInSquare(PoiPos center, int radius, std::uint32_t typeMask,
                       PoiOccupancy occupancy, std::vector<PoiMatch> &out) const;
  void collectInRange(PoiPos center, int radius, std::uint32_t typeMask,
                      PoiOccupancy occupancy, std::vector<PoiMatch> &out) const;
  std::size_t countInRange(PoiPos center, int radius, std::uint32_t typeMask,
                           PoiOccupancy occupancy) const;

  std::optional<PoiPos> findFirst(PoiPos center, int radius,
                                  std::uint32_t typeMask,
                                  PoiOccupancy occupancy,
                                  const PosFilter &filter = {}) const;
  std::optional<PoiMatch> findClosestWithType(PoiPos center, int radius,
                                              std::uint32_t typeMask,
                                              PoiOccupancy occupancy,
                                              const PosFilter &filter = {}) const;
  std::optional<PoiPos> findClosest(PoiPos center, int radius,
                                    std::uint32_t typeMask,
                                    PoiOccupancy occupancy,
                                    const PosFilter &filter = {}) const;
  std::vector<PoiMatch> findClosestN(PoiPos center, int radius,
                                     std::uint32_t typeMask,
                                     PoiOccupancy occupancy, std::size_t limit,
                                     const PosFilter &filter = {}) const;

  // 对齐原版 PortalForcer.findClosestPortalPosition 查询：
  // 在完整世界高度内按水平方形 [-radius..+radius]^2 搜索 NETHER_PORTAL，
  // 按 (distSqr 升序, y 升序) 排列并应用惰性过滤谓词。
  std::optional<PoiPos> findClosestPortal(PoiPos center, int radius,
                                          const PortalFilter &filter = {}) const;

  // 对范围内匹配项执行均匀洗牌，返回第一个通过 filter 的坐标。
  template <class Rng>
  std::optional<PoiPos> getRandom(PoiPos center, int radius,
                                  std::uint32_t typeMask,
                                  PoiOccupancy occupancy, Rng &rng,
                                  const PosFilter &filter = {}) const {
    collectInRange(center, radius, typeMask, occupancy, scratchMatches_);
    for (std::size_t i = scratchMatches_.size(); i > 0; --i) {
      const std::size_t pick =
          static_cast<std::size_t>(rng.nextInt(static_cast<int>(i)));
      std::swap(scratchMatches_[pick], scratchMatches_[i - 1]);
      const PoiPos candidate = scratchMatches_[i - 1].pos;
      if (!filter || filter(candidate))
        return candidate;
    }
    return std::nullopt;
  }

  // 对齐原版 PoiManager.sectionsToVillage：按 3D 26 邻域区段 BFS 计算距离最近已占用村庄 POI 区段的切比雪夫区段距离（0..6，超出返回 7）。
  int sectionsToVillage(int secX, int secY, int secZ) const;
  int sectionsToVillage(PoiPos pos) const {
    return sectionsToVillage(pos.x >> 4, pos.y >> 4, pos.z >> 4);
  }
  bool isVillageCenter(int secX, int secY, int secZ) const;

  static std::uint64_t chunkKey(int chunkX, int chunkZ) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX))
            << 32) |
           static_cast<std::uint32_t>(chunkZ);
  }

private:
  // 按区段最小距离平方排序的候选队列项，用于同心环早停剪枝。
  struct QueuedSection {
    std::int64_t minDistSq = 0;
    int chunkX = 0;
    int chunkZ = 0;
    std::uint16_t sectionIndex = 0;
    const PoiSection *section = nullptr;
  };

  int sectionIndexForY(int y) const noexcept { return (y - minY_) >> 4; }
  int sectionBaseY(int sectionIndex) const noexcept {
    return minY_ + sectionIndex * 16;
  }
  std::uint16_t localPosFor(PoiPos pos, int sectionIndex) const noexcept {
    const int lx = pos.x & 15;
    const int lz = pos.z & 15;
    const int ly = pos.y - sectionBaseY(sectionIndex);
    return static_cast<std::uint16_t>((ly << 8) | (lz << 4) | lx);
  }
  PoiPos worldPosFor(int chunkX, int chunkZ, int sectionIndex,
                     std::uint16_t localPos) const noexcept {
    return PoiPos{chunkX * 16 + static_cast<int>(localPos & 15u),
                  sectionBaseY(sectionIndex) +
                      static_cast<int>((localPos >> 8) & 15u),
                  chunkZ * 16 + static_cast<int>((localPos >> 4) & 15u)};
  }

  PoiChunkColumn &getOrCreateColumn(int chunkX, int chunkZ);
  const PoiChunkColumn *ensureChunkLoaded(int chunkX,
                                          int chunkZ) const noexcept;
  void markColumnDirty(int chunkX, int chunkZ, PoiChunkColumn &col);
  void refreshColumnSectionMasks(PoiChunkColumn &col, int sectionIndex);
  PoiSection &getOrCreateSection(PoiChunkColumn &col, int sectionIndex,
                                 bool markValid = true);
  void enqueueColumnCandidateSections(int chunkX, int chunkZ,
                                      const PoiChunkColumn &col,
                                      std::uint32_t typeMask, PoiPos center,
                                      std::vector<QueuedSection> &queue) const;

  int minY_ = -64;
  int maxY_ = 320;
  int sectionCount_ = 24;
  mutable FlatHashMap<std::uint64_t, PoiChunkColumn, ChunkKeyHash> columns_;
  mutable phmap::flat_hash_set<std::uint64_t, ChunkKeyHash> diskLoadedChunks_;
  DirtyObserver dirtyObserver_;
  ChunkLoader chunkLoader_;
  ChunkSaver chunkSaver_;
  mutable std::vector<QueuedSection> scratchSections_;
  mutable std::vector<PoiMatch> scratchMatches_;
  mutable bool villageDistanceDirty_ = true;
  mutable FlatHashMap<std::int64_t, std::uint8_t> villageDistances_;
  void rebuildVillageDistances() const;
};

} // namespace tuff
