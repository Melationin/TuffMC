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
#include <utility>
#include <vector>

#include "tuff/core/flat_hash_map.hpp"
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_event.hpp"
#include "tuff/simulation/scheduled_tick.hpp"
#include "tuff/world/biome/biome_registry.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/chunk/paletted_container.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/level/dimension.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/chunk/heightmap.hpp"
#include "tuff/world/light/light.hpp"
#include "tuff/world/entity/mob_category.hpp"
#include "tuff/world/item/item_stack.hpp"
#include "tuff/world/level/poi.hpp"

namespace tuff {
enum class PortalKind : std::uint8_t { NetherPortal = 0, EndPortal = 1, EndGateway = 2 };
// 对应 `RotatedPillarBlock.rotatePillar`；传入状态必须拥有 `axis` 属性。
BlockState rotatePillar(BlockState state, Rotation rotation);
// 由于 `Facing` 与 `Direction` 共享 `Down..East` 枚举序，可直接从 `BlockState::packed()`
// 零开销转换，省去按属性名解析字符串的成本。
inline Direction directionOf(const BlockState &state,
                             Direction fallback = Direction::North) {
  return static_cast<Direction>(
      facingOf(state, static_cast<Facing>(fallback)));
}
// 补全默认 `"minecraft:"` 命名空间的规范资源定位符。
std::string canonicalName(std::string name);
// 兼容 `java.util.Random` 的 48 位线性同余随机数流。原版 `ServerLevel.random` 使用遗留
// `RandomSource`；本类按原版源码结构实现，但逐事件精确随机序列不作为跨端兼容硬性要求
// （参见 `docs/entities.md`）。
class Random {
public:
  explicit Random(std::int64_t seed = 0) { setSeed(seed); }
  void setSeed(std::int64_t seed) {
    state_ = (static_cast<std::uint64_t>(seed) ^ 0x5deece66dULL) &
             ((1ULL << 48) - 1);
    haveNextNextGaussian_ = false;
    nextNextGaussian_ = 0.0;
  }
  int nextInt();
  int nextInt(int bound);
  std::int64_t nextLong();
  inline float nextFloat() noexcept {
    return next(24) / static_cast<float>(1 << 24);
  }
  double nextDouble();
  double nextDouble(double min, double max) {
    return min + nextDouble() * (max - min);
  }
  double nextGaussian();
  inline std::uint64_t rawState() const noexcept { return state_; }
  inline void setRawState(std::uint64_t state) noexcept {
    state_ = state & ((1ULL << 48) - 1);
  }
  // 供爆炸射线等热路径将 48-bit Java LCG 种子保存在局部变量/寄存器中批量推进。
  static inline std::uint32_t nextBitsFromState(std::uint64_t &state,
                                                int bits) noexcept {
    state = (state * 0x5deece66dULL + 0xbULL) & ((1ULL << 48) - 1);
    return static_cast<std::uint32_t>(state >> (48 - bits));
  }
  static inline float nextFloatFromState(std::uint64_t &state) noexcept {
    return nextBitsFromState(state, 24) / static_cast<float>(1 << 24);
  }

private:
  inline std::uint32_t next(int bits) noexcept {
    return nextBitsFromState(state_, bits);
  }
  std::uint64_t state_ = 0;
  double nextNextGaussian_ = 0.0;
  bool haveNextNextGaussian_ = false;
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
// 单区块的方块/流体计划刻快照，供区块序列化/反序列化（`ChunkTickSnapshot`）使用。
struct ChunkTickSnapshot {
  std::vector<ScheduledTick> blockTicks;
  std::vector<std::pair<ScheduledTick, FluidRef>> fluidTicks;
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
  BlockPalettedContainer blocks;
  BiomePalettedContainer biomes;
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
template <class Target> struct TickQueueOf;
class BlockEventQueue;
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
  int *consumeHeldCount = nullptr;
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
