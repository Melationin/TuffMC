#pragma once
// 零虚表（Zero-vtable）统一 BlockEntity 核心骨架与类型描述表：
// - 严禁任何虚函数、vptr、RTTI 或 dynamic_cast；所有 concrete 子类均为 final
//   （或 protected 非虚析构的中间基类），通过 std::make_shared<ConcreteBE> 构造，
//   由 shared_ptr 控制块在销毁时直接调用精确类型的非虚析构函数。
// - 热路径通过 BlockEntity::type 枚举分支或静态函数指针表派发，冷路径（NBT 编解码、
//   拆方块副作用、客户端同步标签、模拟信号查询与通用刻）经静态 BlockEntityTypeDesc 表索引。

#include "redstone/core/nbt.hpp"
#include "redstone/world/level/engine_types.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace redstone {

class World;
struct ContainerBlockEntity;

// 方块实体类型枚举（零 RTTI 类型标签）。
enum class BlockEntityType : std::uint8_t {
  Unknown = 0,
  Piston,
  Chest,
  TrappedChest,
  Barrel,
  Dispenser,
  Dropper,
  Hopper,
  Comparator,
  ShulkerBox,
  BrewingStand,
  Furnace,
  BlastFurnace,
  Smoker,
  Count,
};
static_assert(static_cast<std::uint8_t>(BlockEntityType::Unknown) == 0,
              "BlockEntityType::Unknown must stay 0 for zero-init in Block");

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
  using OnDetachFn = void (*)(World &, BlockEntity &);
  using OnBlockStateUpdatedFn = void (*)(World &, Pos, const BlockState &,
                                         const std::shared_ptr<BlockEntity> &);
  using NotifyMutationFn = void (*)(World &, Pos);
  using OnOpenCountChangedFn = void (*)(World &, Pos, const BlockState &,
                                        ContainerBlockEntity &);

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
  OnDetachFn onDetach = nullptr;
  OnBlockStateUpdatedFn onBlockStateUpdated = nullptr;
  NotifyMutationFn notifyMutation = nullptr;
  OnOpenCountChangedFn onOpenCountChanged = nullptr;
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
BlockEntityType blockEntityTypeById(std::string_view id) noexcept;
BlockEntityType blockEntityTypeForBlock(const BlockState &state) noexcept;

nbt::Tag saveBlockEntityWithId(const BlockEntity &be);
std::shared_ptr<BlockEntity> loadBlockEntityFromNbt(const nbt::Tag &tag,
                                                    const BlockState &state);

} // namespace redstone
