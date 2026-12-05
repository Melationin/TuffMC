#pragma once
// 模拟引擎基础数据类型：定义方向与旋转、整格坐标 `Pos` 及其扁平哈希映射、
// `java.util.Random` 兼容随机源、物理几何体（`Vec3`/`VoxelShape`/`Aabb`）、
// 实体尺寸与类型元数据、计划刻与方块事件、方块实体刻槽位以及网络编码用区块快照。
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <deque>
#include <limits>
#include <optional>
#include <queue>
#include <set>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tuff/world/biome/biome_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/light/light.hpp"
#include "tuff/world/entity/mob_category.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/poi.hpp"

namespace tuff {
// 六向方位枚举：严格保持与 `Facing` 相同的 `Down..East` 顺序，使 `directionOf()`
// 可直接重解释属性位域值而不经过字符串解析。
enum class Direction { Down, Up, North, South, West, East };
enum class PortalKind : std::uint8_t { NetherPortal = 0, EndPortal = 1, EndGateway = 2 };
Direction opposite(Direction d);
enum class Rotation { None, Clockwise90, Clockwise180, Counterclockwise90 };
// 对应 `RotatedPillarBlock.rotatePillar`；传入状态必须拥有 `axis` 属性。
BlockState rotatePillar(BlockState state, Rotation rotation);
Direction directionFromString(std::string_view s);
std::string directionName(Direction d);
// 由于 `Facing` 与 `Direction` 共享 `Down..East` 枚举序，可直接从 `BlockState::packed()`
// 零开销转换，省去按属性名解析字符串的成本。
inline Direction directionOf(const BlockState &state,
                             Direction fallback = Direction::North) {
  return static_cast<Direction>(
      facingOf(state, static_cast<Facing>(fallback)));
}
// 补全默认 `"minecraft:"` 命名空间的规范资源定位符。
std::string canonicalName(std::string name);
// 三维整格方块坐标（对应原版 `BlockPos`）。
struct Pos {
  int x = 0, y = 0, z = 0;
  auto operator<=>(const Pos &) const = default;
  // 相邻格（对应 BlockPos.relative）。红石/形状更新热路径每次更新都要调用多次，
  // 因此内联在头文件里，避免每 tick 上百万次跨 TU 调用。
  Pos relative(Direction d) const {
    switch (d) {
    case Direction::Down:
      return {x, y - 1, z};
    case Direction::Up:
      return {x, y + 1, z};
    case Direction::North:
      return {x, y, z - 1};
    case Direction::South:
      return {x, y, z + 1};
    case Direction::West:
      return {x - 1, y, z};
    case Direction::East:
      return {x + 1, y, z};
    }
    return *this;
  }
};
// 与计划刻哈希键保持一致的坐标混合哈希：低位直接决定哈希桶索引，
// 因此通过三路大素数乘法异或链与高低位折叠打散相邻方块坐标，减少桶碰撞。
struct PosHash {
  std::uint64_t operator()(const Pos &p) const noexcept {
    std::uint64_t hash =
        static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) *
        0x9E3779B97F4A7C15ull;
    hash ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.y)) *
            0xC2B2AE3D27D4EB4Full;
    hash ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.z)) *
            0x165667B19E3779F9ull;
    return hash ^ (hash >> 32);
  }
};
// 以 `Pos` 为键的扁平开放寻址哈希表：原版中 `LevelChunk.blockEntities` 与
// `tickersInLevel` 使用 `Object2ObjectOpenHashMap` 而非有序树映射，使用 `FlatHashMap`
// 可避免红黑树节点堆分配并提升热路径局部性。
template <class T> using PosMap = FlatHashMap<Pos, T, PosHash>;
// 兼容 `java.util.Random` 的 48 位线性同余随机数流。原版 `ServerLevel.random` 使用遗留
// `RandomSource`；本类按原版源码结构实现，但逐事件精确随机序列不作为跨端兼容硬性要求
// （参见 `docs/entities.md`）。
class Random {
public:
  explicit Random(std::int64_t seed = 0) { setSeed(seed); }
  void setSeed(std::int64_t seed) {
    state_ = (static_cast<std::uint64_t>(seed) ^ 0x5deece66dULL) &
             ((1ULL << 48) - 1);
  }
  int nextInt();
  int nextInt(int bound);
  std::int64_t nextLong();
  float nextFloat();
  double nextDouble();
  double nextDouble(double min, double max) {
    return min + nextDouble() * (max - min);
  }

private:
  std::uint32_t next(int bits);
  std::uint64_t state_ = 0;
};
// 双精度三维向量：用于实体位置、速度、射线检测与位移计算（对应原版 `Vec3`）。
struct Vec3 {
  double x = 0, y = 0, z = 0;
  Vec3 operator+(const Vec3 &) const;
  Vec3 operator-(const Vec3 &) const;
  Vec3 operator*(double) const;
  Vec3 &operator+=(const Vec3 &);
  double lengthSqr() const;
  double length() const;
  double horizontalDistanceSqr() const;
  double horizontalDistance() const;
  Vec3 normalize() const;
  Vec3 multiply(double x, double y, double z) const;
  Vec3 with(double x, double y, double z) const;
  bool isFinite() const;
};
// 方块体素盒（以 0..16 像素为单位的局部坐标表示单个长方体）。
struct ShapeBox {
  double x0, y0, z0, x1, y1, z1;
  friend bool operator==(const ShapeBox &, const ShapeBox &) = default;
};
// 组合体素形状（由若干 `ShapeBox` 组成，对应原版 `VoxelShape`）。
// 内联存储至多 2 个 `ShapeBox`（零堆分配），仅当盒子数 > 2 时才退回 `overflow_` 堆向量。
class VoxelShape {
public:
  using value_type = ShapeBox;
  using size_type = std::size_t;
  using reference = ShapeBox &;
  using const_reference = const ShapeBox &;
  using iterator = ShapeBox *;
  using const_iterator = const ShapeBox *;

  static constexpr std::uint8_t kOverflowCount = 255;

  VoxelShape() noexcept = default;
  VoxelShape(std::initializer_list<ShapeBox> init) {
    if (init.size() <= 2) {
      count_ = static_cast<std::uint8_t>(init.size());
      std::size_t i = 0;
      for (const ShapeBox &box : init)
        inlineBoxes_[i++] = box;
    } else {
      overflow_.assign(init.begin(), init.end());
      count_ = kOverflowCount;
    }
  }
  VoxelShape(const VoxelShape &other)
      : count_(other.count_), inlineBoxes_(other.inlineBoxes_) {
    if (other.count_ == kOverflowCount)
      overflow_ = other.overflow_;
  }
  VoxelShape(VoxelShape &&other) noexcept
      : count_(other.count_), inlineBoxes_(other.inlineBoxes_) {
    if (other.count_ == kOverflowCount)
      overflow_ = std::move(other.overflow_);
    other.count_ = 0;
  }
  VoxelShape &operator=(const VoxelShape &other) {
    if (this == &other)
      return *this;
    if (other.count_ == kOverflowCount) {
      overflow_ = other.overflow_;
      count_ = kOverflowCount;
    } else {
      inlineBoxes_ = other.inlineBoxes_;
      count_ = other.count_;
      if (!overflow_.empty())
        overflow_.clear();
    }
    return *this;
  }
  VoxelShape &operator=(VoxelShape &&other) noexcept {
    if (this == &other)
      return *this;
    if (other.count_ == kOverflowCount) {
      overflow_ = std::move(other.overflow_);
      count_ = kOverflowCount;
    } else {
      inlineBoxes_ = other.inlineBoxes_;
      count_ = other.count_;
      if (!overflow_.empty())
        overflow_.clear();
    }
    other.count_ = 0;
    return *this;
  }
  ~VoxelShape() = default;

  bool empty() const noexcept { return count_ == 0; }
  std::size_t size() const noexcept {
    return count_ == kOverflowCount ? overflow_.size()
                                    : static_cast<std::size_t>(count_);
  }

  ShapeBox *data() noexcept {
    return count_ == kOverflowCount ? overflow_.data() : inlineBoxes_.data();
  }
  const ShapeBox *data() const noexcept {
    return count_ == kOverflowCount ? overflow_.data() : inlineBoxes_.data();
  }

  iterator begin() noexcept { return data(); }
  iterator end() noexcept { return data() + size(); }
  const_iterator begin() const noexcept { return data(); }
  const_iterator end() const noexcept { return data() + size(); }
  const_iterator cbegin() const noexcept { return data(); }
  const_iterator cend() const noexcept { return data() + size(); }

  ShapeBox &operator[](std::size_t i) noexcept { return data()[i]; }
  const ShapeBox &operator[](std::size_t i) const noexcept { return data()[i]; }

  ShapeBox &front() noexcept { return data()[0]; }
  const ShapeBox &front() const noexcept { return data()[0]; }
  ShapeBox &back() noexcept { return data()[size() - 1]; }
  const ShapeBox &back() const noexcept { return data()[size() - 1]; }

  void push_back(const ShapeBox &box) {
    if (count_ < 2) {
      inlineBoxes_[count_++] = box;
    } else if (count_ == 2) {
      if (overflow_.capacity() < 3)
        overflow_.reserve(4);
      overflow_.push_back(inlineBoxes_[0]);
      overflow_.push_back(inlineBoxes_[1]);
      overflow_.push_back(box);
      count_ = kOverflowCount;
    } else {
      overflow_.push_back(box);
    }
  }

  void emplace_back(double x0, double y0, double z0, double x1, double y1,
                    double z1) {
    push_back(ShapeBox{x0, y0, z0, x1, y1, z1});
  }

  void reserve(std::size_t n) {
    if (count_ == kOverflowCount || n > 2)
      overflow_.reserve(n);
  }

  void clear() noexcept {
    count_ = 0;
    if (!overflow_.empty())
      overflow_.clear();
  }

  bool usesHeap() const noexcept { return count_ == kOverflowCount; }

  bool operator==(const VoxelShape &other) const noexcept {
    const std::size_t n = size();
    if (n != other.size())
      return false;
    const ShapeBox *a = data();
    const ShapeBox *b = other.data();
    for (std::size_t i = 0; i < n; ++i) {
      if (!(a[i] == b[i]))
        return false;
    }
    return true;
  }

private:
  std::uint8_t count_ = 0;
  std::array<ShapeBox, 2> inlineBoxes_{};
  std::vector<ShapeBox> overflow_;
};
// 世界坐标轴对齐包围盒（对应原版 `AABB`，用于实体碰撞箱与空间相交查询）。
struct Aabb {
  double minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;
  static Aabb ofSize(Vec3 center, double width, double height);
  static Aabb ofSize(Vec3 center, double dx, double dy, double dz);
  Aabb move(double x, double y, double z) const;
  Aabb move(const Vec3 &v) const { return move(v.x, v.y, v.z); }
  Aabb expandTowards(const Vec3 &) const;
  Aabb inflate(double x, double y, double z) const;
  Aabb inflate(double amount) const;
  Aabb deflate(double amount) const;
  bool intersects(const Aabb &) const;
  bool intersects(Pos pos) const;
  bool contains(Vec3 point) const;
  Vec3 getCenter() const;
  double getXsize() const { return maxX - minX; }
  double getYsize() const { return maxY - minY; }
  double getZsize() const { return maxZ - minZ; }
};
// 实体姿态枚举，数值与原版 26.1 协议元数据保持一致。
enum class Pose : std::uint8_t {
  Standing = 0,
  FallFlying = 1,
  Sleeping = 2,
  Swimming = 3,
  SpinAttack = 4,
  Crouching = 5,
  LongJumping = 6,
  Dying = 7,
  Croaking = 8,
  UsingTongue = 9,
  Sitting = 10,
  Roaring = 11,
  Sniffing = 12,
  Emerging = 13,
  Digging = 14,
  Sliding = 15,
  Shooting = 16,
  Inhaling = 17,
};
// 对应 26.1 `net.minecraft.world.Difficulty`：数值即协议/存档 id。
// 刷怪相关语义：`PEACEFUL` 下敌对生物不刷新且现存敌对生物立即清除（S-1 的 `checkDespawn`）。
enum class Difficulty : std::uint8_t {
  Peaceful = 0,
  Easy = 1,
  Normal = 2,
  Hard = 3,
};

// 对应 `Difficulty.byId`（`ByIdMap.continuous(..., OutOfBoundsStrategy.WRAP)`）：
// 越界 id 按 4 取模回绕，而不是饱和或抛错。
constexpr Difficulty difficultyFromId(int id) noexcept {
  const int wrapped = ((id % 4) + 4) % 4;
  return static_cast<Difficulty>(static_cast<std::uint8_t>(wrapped));
}

constexpr std::string_view difficultyName(Difficulty difficulty) noexcept {
  switch (difficulty) {
  case Difficulty::Peaceful:
    return "peaceful";
  case Difficulty::Easy:
    return "easy";
  case Difficulty::Normal:
    return "normal";
  case Difficulty::Hard:
    return "hard";
  }
  return "normal";
}

constexpr std::optional<Difficulty>
difficultyFromName(std::string_view name) noexcept {
  if (name == "peaceful")
    return Difficulty::Peaceful;
  if (name == "easy")
    return Difficulty::Easy;
  if (name == "normal")
    return Difficulty::Normal;
  if (name == "hard")
    return Difficulty::Hard;
  return std::nullopt;
}

// 26.1 `DifficultyInstance`：按 `DifficultyInstance.java:35-61` 计算局部有效难度。
struct DifficultyInstance {
  Difficulty base = Difficulty::Normal;
  float effectiveDifficulty = 1.5f;

  static float calculateDifficulty(Difficulty base,
                                   std::int64_t totalGameTime,
                                   std::int64_t localGameTime,
                                   float moonBrightness) noexcept {
    if (base == Difficulty::Peaceful)
      return 0.0f;
    const bool isHard = base == Difficulty::Hard;
    float scale = 0.75f;
    const float globalScale =
        std::clamp((static_cast<float>(totalGameTime) - 72000.0f) / 1440000.0f,
                   0.0f, 1.0f) *
        0.25f;
    scale += globalScale;
    float localScale = 0.0f;
    localScale +=
        std::clamp(static_cast<float>(localGameTime) / 3600000.0f, 0.0f, 1.0f) *
        (isHard ? 1.0f : 0.75f);
    localScale += std::clamp(moonBrightness * 0.25f, 0.0f, globalScale);
    if (base == Difficulty::Easy)
      localScale *= 0.5f;
    scale += localScale;
    return static_cast<float>(static_cast<int>(base)) * scale;
  }

  static DifficultyInstance create(Difficulty base,
                                   std::int64_t totalGameTime,
                                   std::int64_t localGameTime,
                                   float moonBrightness) noexcept {
    return DifficultyInstance{
        base, calculateDifficulty(base, totalGameTime, localGameTime,
                                  moonBrightness)};
  }

  Difficulty difficulty() const noexcept { return base; }
  float getEffectiveDifficulty() const noexcept { return effectiveDifficulty; }
  bool isHard() const noexcept { return effectiveDifficulty >= 3.0f; }
  bool isHarderThan(float requiredDifficulty) const noexcept {
    return effectiveDifficulty > requiredDifficulty;
  }
  // DifficultyInstance.getSpecialMultiplier：<2 为 0，>4 为 1，否则线性。
  float getSpecialMultiplier() const noexcept {
    if (effectiveDifficulty < 2.0f)
      return 0.0f;
    if (effectiveDifficulty > 4.0f)
      return 1.0f;
    return (effectiveDifficulty - 2.0f) / 2.0f;
  }
};

Pose poseFromId(int id);
// 实体碰撞箱尺寸与眼高（对应原版 `EntityDimensions`，支持按幼年/缩放比例缩放或固定尺寸）。
struct EntityDimensions {
  float width = 0.6f;
  float height = 1.8f;
  float eyeHeight = 1.53f;
  bool fixed = false;

  Aabb makeBoundingBox(Vec3 pos) const {
    return makeBoundingBox(pos.x, pos.y, pos.z);
  }
  Aabb makeBoundingBox(double x, double y, double z) const {
    const double half = static_cast<double>(width) / 2.0;
    return {x - half, y, z - half, x + half, y + static_cast<double>(height),
            z + half};
  }
  EntityDimensions scale(float s) const { return scale(s, s); }
  EntityDimensions scale(float widthScale, float heightScale) const {
    if (fixed || (widthScale == 1.0f && heightScale == 1.0f))
      return *this;
    return {width * widthScale, height * heightScale, eyeHeight * heightScale,
            false};
  }
  static EntityDimensions scalable(float width, float height) {
    return {width, height, height * 0.85f, false};
  }
  static EntityDimensions fixedBox(float width, float height) {
    return {width, height, height * 0.85f, true};
  }
  EntityDimensions withEyeHeight(float eh) const {
    return {width, height, eh, fixed};
  }
};
// 实体类型注册表条目：保存碰撞尺寸、协议 ID 及网络同步参数。
struct EntityType {
  std::string name;
  float width = 0.6f;
  float height = 1.8f;
  float eyeHeight = 1.53f;
  bool fireImmune = false;
  bool simulated = false;
  // 对应原版 `EntityType.clientTrackingRange` 与 `updateInterval`：
  // 决定 `ServerEntity` 多久向客户端同步一次受跟踪实体的位置和朝向。
  int updateInterval = 3;
  int clientTrackingRange = 5;
  int protocolId = -1;
  bool canSerialize = true;
  bool canSummon = true;
  // --- 26.1 `EntityType` 刷怪元数据（S-0）---
  // 之所以追加在 11 个既有字段之后并全部给默认值，是为了让 `entity_type_registry.cpp` 中
  // 现有的 157 行位置聚合初始化保持原位（避免逐行错位），真实取值由该文件里按注册顺序
  // 排列的 `kEntitySpawnMetadata` 表统一填充（见 `applyEntitySpawnMetadata`）。
  // 对应 `EntityType.Builder` 的 `category` / `canSpawnFarFromPlayer` /
  // `allowedInPeaceful` / `immuneTo` 四个字段。
  MobCategory category = MobCategory::Misc;
  // 默认值语义见 `Builder` 构造器：`category == CREATURE || category == MISC`。
  bool canSpawnFarFromPlayer = false;
  // 对应 `Builder.allowedInPeaceful`（默认 true，`.notInPeaceful()` 置 false）。
  bool allowedInPeaceful = true;
  // 对应 `ImmutableSet<Block> immuneTo`。保存方块资源 ID 而非方块注册表指针，
  // 以避免静态初始化顺序依赖；26.1 每个 `EntityType` 最多登记一个免疫方块。
  // `{}` 的默认成员初始化器同时抑制 `-Wmissing-field-initializers`：157 行位置聚合初始化
  // 只写到前 11 个字段，缺少显式初始化器的成员会逐行触发该警告。
  std::vector<std::string> immuneTo{};

  // 对应 `EntityType.isImmuneTo(BlockState)` 的方块成员判定部分（不含 `fireImmune` 与
  // `isBurningBlock` 分支——那两条属于 S-2 的 `SpawnPlacements` 谓词）。
  bool isImmuneToBlock(std::string_view blockId) const {
    const std::string normalized = canonicalName(std::string(blockId));
    for (const std::string &entry : immuneTo) {
      if (entry == normalized)
        return true;
    }
    return false;
  }

  EntityDimensions dimensions() const {
    return {width, height, eyeHeight, false};
  }
};
const std::vector<EntityType> &entityRegistry();
const EntityType *entityType(const std::string &name);
const EntityType *entityTypeByProtocolId(int protocolId);
// 物品类型注册表条目（名称与最大堆叠数）。
struct ItemType {
  std::string name;
  int maxStackSize = 64;
};
const std::vector<ItemType> &itemRegistry();
const ItemType *itemType(const std::string &name);
// 计划刻条目（对应原版 `ScheduledTick`）：按目标刻 `trigger`、优先级 `priority` 与全局单调序号 `order` 排序。
struct ScheduledTick {
  Pos pos;
  BlockRef block;
  std::int64_t trigger = 0;
  int priority = 0;
  std::int64_t order = 0;
  bool operator==(const ScheduledTick &) const = default;
};
// 单区块的方块/流体计划刻快照，供区块序列化/反序列化（`ChunkTickSnapshot`）使用。
struct ChunkTickSnapshot {
  std::vector<ScheduledTick> blockTicks;
  std::vector<std::pair<ScheduledTick, FluidRef>> fluidTicks;
};
// 对应原版 `ScheduledTick.DRAIN_ORDER` 与 `ScheduledTick.INTRA_TICK_DRAIN_ORDER`：
// 两者均实现为最小堆反向比较器（因为 `std::priority_queue` 将“较大元素”置于堆顶）。
// `DrainOrder` 在跨刻队列中按 `(trigger, priority, order)` 排出到期刻；
// `IntraOrder` 则在已归入当前刻的同刻容器内仅按 `(priority, order)` 排出。
struct ScheduledTickDrainOrder {
  bool operator()(const ScheduledTick &a, const ScheduledTick &b) const;
};
struct ScheduledTickIntraOrder {
  bool operator()(const ScheduledTick &a, const ScheduledTick &b) const;
};
// 方块事件队列条目（对应原版 `BlockEventData`，如活塞伸/缩、音符盒发声）。
struct BlockEvent {
  Pos pos;
  BlockRef block;
  int type = 0, data = 0;
  bool operator==(const BlockEvent &) const = default;
};
struct BlockEventHash {
  std::size_t operator()(const BlockEvent &event) const;
};
// 调试/诊断事件日志条目。
struct LogEntry {
  std::string kind;
  Pos pos;
  std::string detail;
};
struct PistonMovingBlockEntity;
// 对应原版 `LevelChunk.BoundTickingBlockEntity`：ticker 槽位强持有其移动活塞方块实体，
// 遍历阶段仅以 `removed` 作为唯一存活判定。强持有实体（与原版做法一致）确保即使遍历中途
// 该位置的方块实体被替换或拆除，当前 pass 已取出的引用依然有效；整轮结束后统一压缩清理失效槽位，
// 从而在保证安全的同时维持注册顺序不变。
struct PistonTickerSlot {
  Pos pos;
  std::shared_ptr<PistonMovingBlockEntity> entity;
  bool removed = false;
};
struct ContainerBlockEntity;
struct HopperBlockEntity;
// 容器方块实体刻调度器的休眠状态。
enum class ContainerSleepMode : std::uint8_t {
  Active = 0,
  SleepIndefinite = 1,
  SleepUntil = 2,
};
// 模仿 Lithium 的 `SleepingBlockEntity` / `SleepUntilTimeBlockEntityTickInvoker` 槽位：
// 在 `World::containerTickers` 中保持原有注册顺序的同时，允许空闲或处于冷却期的容器（如漏斗）
// 以零成本跳过每刻轮询，直到库存变更、邻近方块变化或附近 `ItemEntity` 事件将其唤醒。
struct ContainerTickerSlot {
  Pos pos;
  std::shared_ptr<ContainerBlockEntity> entity;
  ContainerSleepMode sleepMode = ContainerSleepMode::Active;
  std::int64_t wakeGameTime = 0;
  bool removed = false;
};
class Entity;
// 方块射线命中结果（对应原版 `BlockHitResult`）。
struct BlockHitResult {
  bool hit = false;
  Pos pos{};
  Direction direction = Direction::Up;
  Vec3 location{};
  bool inside = false;
};
// 实体射线命中结果（对应原版 `EntityHitResult`）。
struct EntityHitResult {
  Entity *entity = nullptr;
  Vec3 location{};
};
class WorldChunkManager;
// 面向网络编码器导出的区块只读快照：完整拷贝调色板、索引数组以及移动活塞方块实体，
// 使耗时的协议封包编码可以在 tick 线程之外安全执行，避免读写正在演进的活跃区块容器。
// （`SectionBiomes` 定义位于 `tuff/world/biome/biome_registry.hpp`。）

struct EntityUuidHash {
  std::size_t operator()(const std::array<std::int32_t, 4> &u) const noexcept {
    const std::uint64_t hi =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(u[0])) << 32) |
        static_cast<std::uint32_t>(u[1]);
    const std::uint64_t lo =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(u[2])) << 32) |
        static_cast<std::uint32_t>(u[3]);
    std::uint64_t key = (hi ^ (lo * 0x9E3779B97F4A7C15ULL)) + 0x9E3779B97F4A7C15ULL;
    key = (key ^ (key >> 30)) * 0xBF58476D1CE4E5B9ULL;
    key = (key ^ (key >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<std::size_t>(key ^ (key >> 31));
  }
};

struct SectionSnapshot {
  std::uint16_t nonEmpty = 0;
  std::uint8_t bits = 0;
  BlockState::Id single = 0;
  std::vector<BlockState::Id> palette;
  std::vector<std::uint8_t> indices8;
  std::vector<std::uint16_t> indices16;
  std::shared_ptr<const SectionBiomes> biomes;
};
struct PistonSnapshot {
  Pos pos;
  BlockState movedState;
  Direction direction = Direction::Down;
  float progressO = 0.0f;
  bool extending = false;
  bool source = false;
};
struct ChunkBlockEntitySnapshot {
  Pos pos;
  std::string typeId;
  nbt::Tag updateTag;
};
struct ChunkSnapshot {
  int minY = 0, maxY = 0;
  std::vector<SectionSnapshot> sections;
  std::vector<ChunkBlockEntitySnapshot> blockEntities;
};
// 原版 `LevelTicks<ScheduledTick>` 按已加载区块分别维护计划刻容器；`ServerLevel` 分别为
// `Block` 与 `Fluid` 各持有一个实例，因此将队列抽象为按目标类型参数化的模板。
// 完整定义放在 `engine` 实现文件中，头文件仅做前置声明以供 `World` 的 `unique_ptr` 成员使用，
// 避免将复杂内部堆/哈希结构暴露给所有包含 `engine.hpp` 的编译单元。
template <class Target> struct ChunkTicksOf;
template <class Target> struct TickQueueOf;
using BlockTickQueue = TickQueueOf<Block>;
using FluidTickQueue = TickQueueOf<Fluid>;

// 爆炸方块交互种类（对应 `Explosion.BlockInteraction` 子集）。
enum class ExplosionBlockInteraction : std::uint8_t {
  Destroy = 0,
  TriggerBlock = 1,
};

// `Block::onExplosionHit` 回调上下文：使用函数指针 + 不透明用户指针传递掉落物收集器，
// 避免在爆炸热路径的每个方块上分配 `std::function`。
struct ExplosionHitContext {
  ExplosionBlockInteraction interaction = ExplosionBlockInteraction::Destroy;
  std::optional<float> explosionRadius;
  Entity *sourceEntity = nullptr;
  void *dropUserData = nullptr;
  void (*onDrop)(void *userData, Pos pos, const ItemStack &stack) = nullptr;
};

class Entity;
class World;

// 对应原版 26.1 `ExplosionDamageCalculator`：允许调用方（如 `RespawnAnchorBlock.explode`）
// 在爆炸射线路径上覆写指定格子的抗爆值或可破坏判定，保持零堆分配与零虚表开销。
struct ExplosionDamageCalculator {
  void *userData = nullptr;
  std::optional<float> (*getBlockExplosionResistance)(
      void *userData, const World &world, Pos pos, const BlockState &state,
      const FluidState &fluid,
      std::optional<float> defaultResistance) = nullptr;
  bool (*shouldBlockExplode)(void *userData, const World &world, Pos pos,
                             const BlockState &state, float power) = nullptr;
};

// `Block::useItemOn` / `Block::useWithoutItem` 玩家交互上下文：通过回调解耦容器界面打开与睡眠逻辑，
// 使 `world/block` 层不依赖 `network/session`。
struct BlockUseContext {
  Direction playerHorizontalFacing = Direction::South;
  float playerYaw = 0.0f;
  float playerPitch = 0.0f;
  Direction clickedFace = Direction::Up;
  double hitX = 0.5;
  double hitY = 0.5;
  double hitZ = 0.5;
  bool sneaking = false;
  bool creative = true;
  int permissionLevel = 0;
  const ItemStack *heldItem = nullptr;
  bool *consumeHeldItem = nullptr;
  Entity *sourceEntity = nullptr;
  void *userData = nullptr;
  void (*openContainer)(void *userData, Pos pos,
                        const BlockState &state) = nullptr;
  void (*sleepInBed)(void *userData, Pos pos) = nullptr;
  int selectedHotbarSlot = 0;
  std::function<ItemStack(int hotbarSlot)> getHotbarSlot;
  std::function<void(int hotbarSlot, ItemStack)> setHotbarSlot;
  std::function<bool(const ItemStack &)> giveItem;
};

// `Block::canBeReplaced` / `Block::getStateForPlacement` 放置上下文（对应原版 `BlockPlaceContext`）。
struct BlockPlaceContext {
  Pos clickedPos{};
  Pos targetPos{};
  Direction clickedFace = Direction::Up;
  Direction horizontalFacing = Direction::South;
  float playerYaw = 0.0f;
  float playerPitch = 0.0f;
  double hitX = 0.5;
  double hitY = 0.5;
  double hitZ = 0.5;
  bool sneaking = false;
  bool replacingClickedOnBlock = false;
  const ItemStack *heldItem = nullptr;
  Entity *sourceEntity = nullptr;
};

// 对应原版 `Direction.orderedByNearest`：按偏航/俯仰角计算视线向量分量大小排序的 6 个方向。
std::array<Direction, 6> lookingDirections(float yaw, float pitch);

namespace detail {
struct WorldBehaviours;
}
} // namespace tuff
