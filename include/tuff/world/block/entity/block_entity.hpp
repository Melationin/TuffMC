#pragma once
// 零虚表（Zero-vtable）统一 BlockEntity 核心骨架与类型描述表：
// - 严禁任何虚函数、vptr、RTTI 或 dynamic_cast；所有 concrete 子类均为 final
//   （或 protected 非虚析构的中间基类），通过 std::make_shared<ConcreteBE> 构造，
//   由 shared_ptr 控制块在销毁时直接调用精确类型的非虚析构函数。
// - 热路径通过 BlockEntity::type 枚举分支或静态函数指针表派发，冷路径（NBT 编解码、
//   拆方块副作用、客户端同步标签、模拟信号查询与通用刻）经静态 BlockEntityTypeDesc 表索引。

#include "tuff/core/nbt.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tuff {

class World;
struct ContainerBlockEntity;
struct ItemStack;

// 方块实体类型枚举（零 RTTI 类型标签）。
//
// **顺序不变式**：除 `Unknown = 0` 外，枚举值必须与
// `assets/protocol775/block_entity_types.tsv` 的协议 ID 逐行对应，即
// `static_cast<uint8_t>(T) == protocolId(T) + 1`。协议 ID 0 是 `minecraft:furnace`，
// 因此 `Furnace` 必须是 1。`blockEntityProtocolId()` 靠这条不变式做 O(1) 换算，
// `tests/block_entity_tests.cpp` 对 49 项做逐行断言。
//
// 26.1 的 `BlockEntityType.java` 字段声明顺序与协议 id 顺序**不同**（协议按 id 排序），
// 所以这里以导出的 TSV 为准，而不是以 Java 源码顺序为准。
enum class BlockEntityType : std::uint8_t {
  Unknown = 0,
  Furnace = 1,
  Chest,
  TrappedChest,
  EnderChest,
  Jukebox,
  Dispenser,
  Dropper,
  Sign,
  HangingSign,
  MobSpawner,
  CreakingHeart,
  Piston,
  BrewingStand,
  EnchantingTable,
  EndPortal,
  Beacon,
  Skull,
  DaylightDetector,
  Hopper,
  Comparator,
  Banner,
  StructureBlock,
  EndGateway,
  CommandBlock,
  ShulkerBox,
  Bed,
  Conduit,
  Barrel,
  Smoker,
  BlastFurnace,
  Lectern,
  Bell,
  Jigsaw,
  Campfire,
  Beehive,
  SculkSensor,
  CalibratedSculkSensor,
  SculkCatalyst,
  SculkShrieker,
  ChiseledBookshelf,
  Shelf,
  BrushableBlock,
  DecoratedPot,
  Crafter,
  TrialSpawner,
  Vault,
  TestBlock,
  TestInstanceBlock,
  CopperGolemStatue,
  Count,
};
static_assert(static_cast<std::uint8_t>(BlockEntityType::Unknown) == 0,
              "BlockEntityType::Unknown must stay 0 for zero-init in Block");
static_assert(static_cast<std::uint8_t>(BlockEntityType::Furnace) == 1,
              "minecraft:furnace is protocol block entity type id 0");
static_assert(static_cast<std::uint8_t>(BlockEntityType::Count) == 50,
              "Unknown + 49 protocol block entity types");

// 协议 ID 换算：TSV 第 0 行是 furnace，故协议 ID = 枚举值 - 1。
inline int blockEntityProtocolId(BlockEntityType type) noexcept {
  return static_cast<int>(type) - 1;
}

// 非多态 BlockEntity 公共基类（零虚表、零 RTTI）。
// extraNbt 用于在已知类型上无损保留未建模的扩展字段（如 CustomName/Lock/LootTable）。
struct BlockEntity {
  BlockEntityType type = BlockEntityType::Unknown;
  bool removed = false;
  Pos pos{};
  BlockState cachedState{};
  std::unique_ptr<nbt::Tag> extraNbt;

  BlockEntity(const BlockEntity &) = delete;
  BlockEntity &operator=(const BlockEntity &) = delete;

protected:
  BlockEntity() = default;
  explicit BlockEntity(BlockEntityType type, Pos pos = {},
                       BlockState cachedState = {}) noexcept
      : type(type), pos(pos), cachedState(cachedState) {}
  BlockEntity(BlockEntity &&) noexcept = default;
  BlockEntity &operator=(BlockEntity &&) noexcept = default;
  ~BlockEntity() = default;
};

// 比较器方块实体（对应原版 ComparatorBlockEntity）：持久化输出模拟强度 OutputSignal。
struct ComparatorBlockEntity final : BlockEntity {
  ComparatorBlockEntity() : BlockEntity(BlockEntityType::Comparator) {}
  explicit ComparatorBlockEntity(Pos pos, BlockState cachedState = {},
                                 int outputSignal = 0) noexcept
      : BlockEntity(BlockEntityType::Comparator, pos, cachedState),
        outputSignal(outputSignal) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Comparator;
  }

  int outputSignal = 0;
};

// 最小可用骨架方块实体（Batch 4 新增的 36 种类型共用）。
//
// 存在原因：Batch 4 只做「框架 + 类型识别 + NBT 往返」，各 BE 的具体业务逻辑分别落在
// Batch 5 / 9 / 10。为了在不写任何业务逻辑的前提下同时满足
//   (a) 类型能被正确识别（`type` 是具体枚举值，不是 `Unknown`），
//   (b) 已知字段能被读出来、未建模字段一个字节都不丢，
// 骨架把「本类型声明的已知字段」存进具名槽位表，其余字段照旧进 `BlockEntity::extraNbt`。
//
// 不变量：
//   * `fields` 里只出现在 `BlockEntityTypeDesc::knownNbtFields` 中的键（这是本类型 tie
//     到 Java `saveAdditional`/`loadAdditional` 的键集合），其它键一律留在 `extraNbt`。
//   * `saveAdditional` 原样回写每个已知字段的**原始 Tag**（含 Tag 类型、list 元素类型、
//     compound 键序），不做任何"规范化"，因此不丢数据。
//   * `known` 只用于区分"读到了但类型是缺省空值"与"根本没读到"，不参与编码。
struct SkeletonBlockEntity final : BlockEntity {
  SkeletonBlockEntity() : BlockEntity(BlockEntityType::Unknown) {}
  explicit SkeletonBlockEntity(BlockEntityType type, Pos pos,
                               BlockState cachedState = {})
      : BlockEntity(type, pos, cachedState) {}

  // 骨架类型集合：Batch 4 里没有任何具体业务逻辑的 36 种。
  static bool isSkeletonType(BlockEntityType t) noexcept;

  static bool matchesType(BlockEntityType t) noexcept {
    return isSkeletonType(t);
  }

  // 按 `knownNbtFields` 的顺序保存已知字段的原始 Tag；缺失的字段保持 `nbt::Tag{}`
  // （`type == 0`，即 TAG_End），`saveAdditional` 跳过它们——这与 Java 的
  // `storeNullable`/`if (!isEmpty()) store(...)` 在"没有值就不写"这一点上一致。
  std::vector<nbt::Tag> fields;
  // 已知字段是否在 NBT 中出现过；仅用于区分缺省值，不参与编码。
  std::vector<bool> known;

  bool hasField(std::size_t index) const noexcept {
    return index < fields.size() && fields[index].type() != 0;
  }
  const nbt::Tag *field(std::size_t index) const noexcept {
    return hasField(index) ? &fields[index] : nullptr;
  }
  void setField(std::size_t index, nbt::Tag value);
};

// 未知方块实体占位载体：无损保留原始 NBT id 与完整复合标签，避免加载后写盘丢失。
struct UnknownBlockEntity final : BlockEntity {
  UnknownBlockEntity() : BlockEntity(BlockEntityType::Unknown) {}
  explicit UnknownBlockEntity(Pos pos, std::string rawId, nbt::Tag rawNbt,
                              BlockState cachedState = {})
      : BlockEntity(BlockEntityType::Unknown, pos, cachedState),
        rawId(std::move(rawId)),
        rawNbt(std::move(rawNbt)) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Unknown;
  }

  std::string rawId;
  nbt::Tag rawNbt;
};

static_assert(!std::is_polymorphic_v<BlockEntity>);
static_assert(!std::is_polymorphic_v<ComparatorBlockEntity>);
static_assert(!std::is_polymorphic_v<SkeletonBlockEntity>);
static_assert(!std::is_polymorphic_v<UnknownBlockEntity>);

// 零 RTTI 类型安全转换：依赖目标类型静态提供的 matchesType(BlockEntityType)。
template <class T> T *blockEntityCast(BlockEntity *be) noexcept {
  using BaseT = std::remove_const_t<T>;
  if constexpr (std::is_same_v<BaseT, BlockEntity>) {
    return be;
  } else {
    return (be && BaseT::matchesType(be->type)) ? static_cast<T *>(be)
                                                : nullptr;
  }
}

template <class T> const T *blockEntityCast(const BlockEntity *be) noexcept {
  using BaseT = std::remove_const_t<T>;
  if constexpr (std::is_same_v<BaseT, BlockEntity>) {
    return be;
  } else {
    return (be && BaseT::matchesType(be->type)) ? static_cast<const T *>(be)
                                                : nullptr;
  }
}

template <class T, class U>
  requires std::is_base_of_v<BlockEntity, std::remove_const_t<U>>
std::shared_ptr<T> blockEntityCast(const std::shared_ptr<U> &be) noexcept {
  using BaseT = std::remove_const_t<T>;
  static_assert(!std::is_const_v<U> || std::is_const_v<T>,
                "blockEntityCast cannot drop const qualifier");
  if constexpr (std::is_same_v<BaseT, std::remove_const_t<U>>) {
    return be;
  } else {
    return (be && BaseT::matchesType(be->type))
               ? std::static_pointer_cast<T>(be)
               : nullptr;
  }
}

// BlockEntityTypeDesc 行为标志位。
enum class BlockEntityFlags : std::uint32_t {
  None = 0,
  IsContainer = 1u << 0,
  HasCustomTicker = 1u << 1,
  HasGenericTicker = 1u << 2,
  ClientSynced = 1u << 3,
  AutoEnsureOnPlace = 1u << 4,
};

constexpr std::uint32_t blockEntityFlag(BlockEntityFlags f) noexcept {
  return static_cast<std::uint32_t>(f);
}

constexpr std::uint32_t operator|(BlockEntityFlags a,
                                  BlockEntityFlags b) noexcept {
  return blockEntityFlag(a) | blockEntityFlag(b);
}

constexpr std::uint32_t operator|(std::uint32_t a,
                                  BlockEntityFlags b) noexcept {
  return a | blockEntityFlag(b);
}

// 静态类型描述表条目：以 BlockEntityType 为下标进行 O(1) 派发与元数据查询。
struct BlockEntityTypeDesc {
  using CreateFn = std::shared_ptr<BlockEntity> (*)(Pos, const BlockState &);
  using SaveAdditionalFn = void (*)(const BlockEntity &, nbt::Tag &);
  using LoadAdditionalFn = void (*)(BlockEntity &, const nbt::Tag &);
  using PreRemoveSideEffectsFn = void (*)(World &, Pos, const BlockState &,
                                          BlockEntity &, bool dropItems);
  using BuildUpdateTagFn = bool (*)(const BlockEntity &, nbt::Tag &);
  using AnalogOutputFn = int (*)(World &, Pos, const BlockState &,
                                 const BlockEntity &);
  using TickServerFn = void (*)(World &, Pos, const BlockState &,
                                BlockEntity &);
  using RegisterTickerFn = void (*)(World &,
                                    const std::shared_ptr<BlockEntity> &);
  using UnregisterTickerFn = bool (*)(World &, Pos);
  using OnLoadedFn = void (*)(BlockEntity &);
  using OnAttachFn = void (*)(World &, BlockEntity &);
  using OnDetachFn = void (*)(World &, BlockEntity &);
  using OnBlockStateUpdatedFn = void (*)(World &, Pos, const BlockState &,
                                         const std::shared_ptr<BlockEntity> &);
  using NotifyMutationFn = void (*)(World &, Pos);
  using OnOpenCountChangedFn = void (*)(World &, Pos, const BlockState &,
                                        ContainerBlockEntity &,
                                        int previousCount);
  using TriggerEventFn = bool (*)(World &, Pos, const BlockState &,
                                  BlockEntity &, int type, int data);

  BlockEntityType type = BlockEntityType::Unknown;
  std::string_view id;
  std::uint32_t flags = 0;
  CreateFn create = nullptr;
  SaveAdditionalFn saveAdditional = nullptr;
  LoadAdditionalFn loadAdditional = nullptr;
  PreRemoveSideEffectsFn preRemoveSideEffects = nullptr;
  BuildUpdateTagFn buildUpdateTag = nullptr;
  AnalogOutputFn analogOutput = nullptr;
  TickServerFn tickServer = nullptr;
  RegisterTickerFn registerTicker = nullptr;
  UnregisterTickerFn unregisterTicker = nullptr;
  OnLoadedFn onLoaded = nullptr;
  OnAttachFn onAttach = nullptr;
  OnDetachFn onDetach = nullptr;
  OnBlockStateUpdatedFn onBlockStateUpdated = nullptr;
  NotifyMutationFn notifyMutation = nullptr;
  OnOpenCountChangedFn onOpenCountChanged = nullptr;
  TriggerEventFn triggerEvent = nullptr;
  std::span<const std::string_view> knownNbtFields{};
  int singleMenuTypeId = -1;
  int doubleMenuTypeId = -1;
  std::string_view singleTitle{};
  std::string_view doubleTitle{};

  constexpr bool isContainer() const noexcept {
    return (flags & blockEntityFlag(BlockEntityFlags::IsContainer)) != 0;
  }
  constexpr bool hasCustomTicker() const noexcept {
    return (flags & blockEntityFlag(BlockEntityFlags::HasCustomTicker)) != 0;
  }
  constexpr bool hasGenericTicker() const noexcept {
    return (flags & blockEntityFlag(BlockEntityFlags::HasGenericTicker)) != 0;
  }
  constexpr bool clientSynced() const noexcept {
    return (flags & blockEntityFlag(BlockEntityFlags::ClientSynced)) != 0;
  }
  constexpr bool autoEnsureOnPlace() const noexcept {
    return (flags & blockEntityFlag(BlockEntityFlags::AutoEnsureOnPlace)) != 0;
  }
  constexpr int menuTypeId(int slotCount) const noexcept {
    return slotCount > 27 ? doubleMenuTypeId : singleMenuTypeId;
  }
  constexpr std::string_view menuTitle(int slotCount) const noexcept {
    return slotCount > 27 ? doubleTitle : singleTitle;
  }
};

const BlockEntityTypeDesc &blockEntityTypeDesc(BlockEntityType type) noexcept;
inline bool isContainerBlockEntityType(BlockEntityType type) noexcept {
  return blockEntityTypeDesc(type).isContainer();
}
// 对应原版继承自 RandomizableContainerBlockEntity 的容器子集（不含熔炉族与酿造台）。
inline constexpr bool
isRandomizableContainerBlockEntityType(BlockEntityType type) noexcept {
  switch (type) {
  case BlockEntityType::Chest:
  case BlockEntityType::TrappedChest:
  case BlockEntityType::Barrel:
  case BlockEntityType::ShulkerBox:
  case BlockEntityType::Dispenser:
  case BlockEntityType::Dropper:
  case BlockEntityType::Hopper:
  case BlockEntityType::Crafter:
    return true;
  default:
    return false;
  }
}
// 对应原版 BlockEntityType.onlyOpCanSetNbt()（BlockEntityType.java:269,309-311）。
inline constexpr bool
blockEntityTypeOnlyOpCanSetNbt(BlockEntityType type) noexcept {
  switch (type) {
  case BlockEntityType::CommandBlock:
  case BlockEntityType::Lectern:
  case BlockEntityType::Sign:
  case BlockEntityType::HangingSign:
  case BlockEntityType::MobSpawner:
  case BlockEntityType::TrialSpawner:
    return true;
  default:
    return false;
  }
}
BlockEntityType blockEntityTypeById(std::string_view id) noexcept;
BlockEntityType blockEntityTypeForBlock(const BlockState &state) noexcept;
bool baseEntityBlockTriggerEvent(World &world, Pos pos, const BlockState &state,
                                 int type, int data);

nbt::Tag saveBlockEntityWithId(const BlockEntity &be);
bool canUnlockContainer(const std::optional<nbt::Tag> &lockKey,
                        const ItemStack &held);

// 按 NBT 键名读取骨架方块实体的已知字段；不是骨架类型、或该字段在原始 NBT 里
// 不存在时返回 nullptr。Batch 5/9/10 给骨架装上真实成员后，这些键会改由类型自己的
// `saveAdditional`/`loadAdditional` 处理，本函数随之退化为只服务测试与调试。
const nbt::Tag *skeletonBlockEntityField(const BlockEntity &be,
                                         std::string_view key) noexcept;
std::shared_ptr<BlockEntity> loadBlockEntityFromNbt(const nbt::Tag &tag,
                                                    const BlockState &state);
// 对应 BlockItem.updateBlockStateFromTag / BlockItemStateProperties.apply：
// 将物品 `minecraft:block_state` 中的合法属性覆盖到已放置的方块状态上。
BlockState applyBlockStateComponent(const BlockState &placedState,
                                    const ItemStack &stack);
// 对应 BlockItem.updateCustomBlockEntityTag + TypedEntityData.loadInto：
// 在 applyItemComponentsToBlockEntity 之前合并类型匹配的 `minecraft:block_entity_data`
//（对 OP-only 方块实体受 allowOpOnly 约束）。
bool applyTypedBlockEntityData(World &world, Pos pos,
                               const BlockState &placedState,
                               const ItemStack &stack,
                               bool allowOpOnly = false);
void applyItemComponentsToBlockEntity(BlockEntity &entity,
                                      const ItemStack &stack);
void removeBlockEntityComponentsFromTag(BlockEntityType type, nbt::Tag &tag);

} // namespace tuff
