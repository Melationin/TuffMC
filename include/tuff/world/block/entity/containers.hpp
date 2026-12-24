#pragma once
// 容器方块实体系统：定义箱子（含双箱合并）、木桶、发射器、投掷器与漏斗的库存基类、
// 缓存摘要机制、休眠漏斗观察者唤醒、世界生命周期集成以及方块行为回调接口。

#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace tuff {

class Item;
class RecipeRegistry;
class ServerPlayer;
struct DispenserBlockEntity;
struct HopperBlockEntity;
struct ResolvedContainerView;

// 容器方块实体的基础状态（对应原版 RandomizableContainerBlockEntity 子集）。
// 维护类似 Lithium 的 modCount 与惰性槽位摘要缓存，避免未修改的容器在空/满判断或
// 比较器信号查询时反复线性扫描；同时在槽位变动或容器被移除时唤醒已注册的休眠漏斗观察者。
struct ContainerBlockEntity : BlockEntity {
  explicit ContainerBlockEntity(BlockEntityType type, Pos pos, int slotCount);

  static bool matchesType(BlockEntityType t) noexcept {
    return isContainerBlockEntityType(t);
  }

  std::vector<ItemStack> items;
  std::optional<std::string> lootTable;
  std::int64_t lootTableSeed = 0;
  std::optional<nbt::Tag> lockKey;
  struct ActiveOpener {
    int entityId = 0;
    double interactionRange = 4.5;
  };
  std::uint64_t modCount = 1;
  int openCount = 0;
  double maxInteractionRange = 0.0;
  std::vector<ActiveOpener> activeOpeners;
  std::vector<std::weak_ptr<HopperBlockEntity>> watchers;

  bool isLocked() const noexcept {
    return lockKey.has_value() && !lockKey->isEnd();
  }
  bool canUnlock(const ItemStack &held, bool isSpectator = false) const {
    return isSpectator || canUnlockContainer(lockKey, held);
  }

  void setLootTable(std::optional<std::string> id, std::int64_t seed = 0);
  bool tryLoadLootTable(const nbt::Tag &in);
  bool trySaveLootTable(nbt::Tag &out) const;
  bool unpackLootTable(World &world, ServerPlayer *player = nullptr);

  int containerSize() const { return static_cast<int>(items.size()); }
  int maxStackSize() const noexcept { return 99; }
  int maxStackSize(const ItemStack &stack) const;
  const ItemStack &getItem(int slot) const;
  void setItem(int slot, const ItemStack &stack);
  // 对应 ContainerHelper.loadAllItems：直接恢复已解码堆叠，不经 64 上限截断或触发炉灶重置。
  void restoreLoadedItem(int slot, ItemStack stack);
  ItemStack removeItem(int slot, int amount);
  ItemStack removeItemNoUpdate(int slot);
  bool isEmpty() const;
  bool isInventoryFull() const;
  int occupiedSlotCount() const;
  int fullSlotCount() const;
  int singleContainerComparatorSignal() const;
  bool canPlaceItem(int slot, const ItemStack &stack) const;
  void setChanged(World &world);
  void addWatcher(const std::shared_ptr<HopperBlockEntity> &hopper);
  void wakeWatchers(World &world);
  void invalidateWatchers(World &world);

protected:
  ContainerBlockEntity(ContainerBlockEntity &&) noexcept = default;
  ContainerBlockEntity &operator=(ContainerBlockEntity &&) noexcept = default;
  ~ContainerBlockEntity() = default;
  void markMutated();
  void refreshSummary() const;

private:
  mutable std::uint64_t cachedSummaryMod_ = 0;
  mutable bool cachedEmpty_ = true;
  mutable bool cachedFull_ = false;
  mutable int cachedOccupied_ = 0;
  mutable int cachedFullCount_ = 0;
  mutable int cachedSignal_ = 0;
};

// 箱子/陷阱箱方块实体（固定 27 槽）。
struct ChestBlockEntity final : ContainerBlockEntity {
  explicit ChestBlockEntity(Pos pos, bool trapped = false)
      : ContainerBlockEntity(trapped ? BlockEntityType::TrappedChest
                                     : BlockEntityType::Chest,
                             pos, 27) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Chest || t == BlockEntityType::TrappedChest;
  }

  // 非持久化客户端盖子目标态（ChestBlockEntity.triggerEvent(1, data > 0)）。
  bool lidShouldBeOpen = false;
};

// 木桶方块实体（固定 27 槽）。
struct BarrelBlockEntity final : ContainerBlockEntity {
  explicit BarrelBlockEntity(Pos pos)
      : ContainerBlockEntity(BlockEntityType::Barrel, pos, 27) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Barrel;
  }
};

enum class ShulkerAnimationStatus : std::uint8_t {
  Closed = 0,
  Opening = 1,
  Opened = 2,
  Closing = 3,
};

// 潜影盒方块实体（固定 27 槽）。
struct ShulkerBoxBlockEntity final : ContainerBlockEntity {
  explicit ShulkerBoxBlockEntity(Pos pos)
      : ContainerBlockEntity(BlockEntityType::ShulkerBox, pos, 27) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::ShulkerBox;
  }

  // 非持久化动画阶段与盖子进度（ShulkerBoxBlockEntity.java:47-49）。
  ShulkerAnimationStatus animationStatus = ShulkerAnimationStatus::Closed;
  float progress = 0.0f;
  float progressOld = 0.0f;

  bool isClosed() const noexcept {
    return animationStatus == ShulkerAnimationStatus::Closed;
  }
  float getProgress(float partialTick = 1.0f) const noexcept {
    return progressOld + partialTick * (progress - progressOld);
  }
  Aabb getBoundingBox(const BlockState &state) const noexcept;
};

// 酿造台方块实体（固定 5 槽：0..2 药水瓶、3 原料、4 烈焰粉燃料）。
struct BrewingStandBlockEntity final : ContainerBlockEntity {
  explicit BrewingStandBlockEntity(Pos pos)
      : ContainerBlockEntity(BlockEntityType::BrewingStand, pos, 5) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::BrewingStand;
  }

  int brewTime = 0;
  int fuel = 0;
  std::string brewingIngredient;
  std::array<bool, 3> lastPotionCount{false, false, false};
  bool potionCountInitialized = false;
};

// 熔炉/高炉/烟熏炉通用方块实体（固定 3 槽：0=原料，1=燃料，2=输出），
// 对应原版 AbstractFurnaceBlockEntity（无虚表实现）。
struct AbstractFurnaceBlockEntity final : ContainerBlockEntity {
  AbstractFurnaceBlockEntity(BlockEntityType type, Pos pos)
      : ContainerBlockEntity(type, pos, 3) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Furnace ||
           t == BlockEntityType::BlastFurnace ||
           t == BlockEntityType::Smoker;
  }

  int litTimeRemaining = 0;
  int litTotalTime = 0;
  int cookingTimer = 0;
  int cookingTotalTime = 0;
  std::map<std::string, int> recipesUsed;
  // 非持久化最近命中配方键（对应 AbstractFurnaceBlockEntity.quickCheck）。
  std::string lastRecipeId;
  // 可选自定义配方表覆盖（默认 nullptr 时使用 defaultRecipeRegistry()）。
  const RecipeRegistry *recipeRegistryOverride = nullptr;
};

// 发射器/投掷器方块实体（固定 9 槽）。
struct DispenserBlockEntity final : ContainerBlockEntity {
  explicit DispenserBlockEntity(Pos pos, bool dropper = false)
      : ContainerBlockEntity(dropper ? BlockEntityType::Dropper
                                     : BlockEntityType::Dispenser,
                             pos, 9) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Dispenser || t == BlockEntityType::Dropper;
  }

  // 对应原版 DispenserBlockEntity.getRandomSlot：先解包战利品表，再使用 World::random 蓄水池抽样选取非空槽。
  int getRandomSlot(World &world);
  // 对应原版 DispenserBlockEntity.insertItem：按槽位 0..8 单趟遍历，遇到空槽或相同堆叠即填入/合并；返回剩余物品。
  ItemStack insertItem(World &world, const ItemStack &stack);
};

// 合成器方块实体（固定 9 槽）：持久化 disabled_slots、crafting_ticks_remaining 与 triggered。
struct CrafterBlockEntity final : ContainerBlockEntity {
  explicit CrafterBlockEntity(Pos pos)
      : ContainerBlockEntity(BlockEntityType::Crafter, pos, 9) {}

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Crafter;
  }

  std::array<bool, 9> disabledSlots{};
  int craftingTicksRemaining = 0;
  bool triggered = false;

  bool isSlotDisabled(int slotId) const noexcept {
    return slotId >= 0 && slotId < 9 &&
           disabledSlots[static_cast<std::size_t>(slotId)];
  }
  bool slotCanBeDisabled(int slotId) const noexcept {
    return slotId >= 0 && slotId < 9 && getItem(slotId).empty();
  }
  void setSlotDisabled(int slotId, bool disabled);
  void setSlotState(World &world, int slotId, bool enabled);
  int getRedstoneSignal() const;
};

// 漏斗方块实体（固定 5 槽）：继承 enable_shared_from_this 以便向相邻容器注册 weak_ptr 观察者，
// 在无物品可传输时进入休眠，仅当邻近库存变化时被精确唤醒以减少逐刻轮询开销。
struct HopperBlockEntity final
    : ContainerBlockEntity,
      std::enable_shared_from_this<HopperBlockEntity> {
  explicit HopperBlockEntity(Pos pos);

  static constexpr bool matchesType(BlockEntityType t) noexcept {
    return t == BlockEntityType::Hopper;
  }

  // Several overlapping inventories require another random choice next tick.
  bool retryEntitySelection = false;
  // Non-persistent links survive wake/sleep cycles, but not a layout change.
  enum class SleepLinks : std::uint8_t { None, SelfOnly, Full };
  SleepLinks sleepLinks = SleepLinks::None;
  bool watchesItems = false;
  std::vector<std::weak_ptr<ContainerBlockEntity>> watchedContainers;
  int cooldownTime = -1;
  std::int64_t tickedGameTime = 0;
  Direction facing = Direction::Down;

  void setCooldown(World *world, int time);
  bool isOnCooldown() const { return cooldownTime > 0; }
  bool isOnCustomCooldown() const { return cooldownTime > 8; }
  void wake(World &world);
  void wakeFromWatcher(World &world);
  void detachSleepWatchers(World &world);
  void sleepIndefinite(World &world);
  void sleepOnlyCurrentTick(World &world);
};

static_assert(!std::is_polymorphic_v<ContainerBlockEntity>);
static_assert(!std::is_polymorphic_v<ChestBlockEntity>);
static_assert(!std::is_polymorphic_v<BarrelBlockEntity>);
static_assert(!std::is_polymorphic_v<ShulkerBoxBlockEntity>);
static_assert(!std::is_polymorphic_v<DispenserBlockEntity>);
static_assert(!std::is_polymorphic_v<CrafterBlockEntity>);
static_assert(!std::is_polymorphic_v<HopperBlockEntity>);
static_assert(!std::is_polymorphic_v<BrewingStandBlockEntity>);
static_assert(!std::is_polymorphic_v<AbstractFurnaceBlockEntity>);

// 容器方块分类辅助函数。
bool isAnyChestBlock(const BlockState &state);
bool canChestsConnect(const World &world, const BlockState &a,
                      const BlockState &b);
bool canChestsConnect(const BlockState &a, const BlockState &b);

// 世界生命周期集成接口：由方块放置回调、存档导入与 World::tick 调用。
void ensureContainerBlockEntity(World &world, Pos pos, const BlockState &state);
void dropContainerContents(World &world, Pos pos, ContainerBlockEntity &entity);
void dropContainerStack(World &world, Pos pos, ItemStack stack);
void tickContainerBlockEntities(World &world);

// 发射器物品行为注册表（对应原版 `DispenserBlock.DISPENSER_REGISTRY` 与
// `DispenseItemBehavior`）：按 `const Item *`（内部扁平表按 `Item::id()` 索引）
// 零运行时字符串匹配地派发；未注册物品回退到 `defaultDispenseItemBehavior`。
struct DispenseSource {
  World &world;
  Pos pos;
  BlockState state;
  Direction facing;
  DispenserBlockEntity &entity;
  int slot;
};
using DispenseItemBehaviorFn = ItemStack (*)(const DispenseSource &source,
                                             const Item &item,
                                             ItemStack stack);
DispenseItemBehaviorFn lookupDispenseBehavior(const Item *item) noexcept;
bool hasCustomDispenseBehavior(const Item *item) noexcept;
ItemStack defaultDispenseItemBehavior(const DispenseSource &source,
                                      const Item &item, ItemStack stack);

// 容器方块状态查询与界面辅助函数（支持大箱子双端合并逻辑）。
int containerComparatorSignal(World &world, Pos pos, const BlockState &state);
int trappedChestSignal(const World &world, Pos pos);
void containerUpdateOpenCount(World &world, ContainerBlockEntity &entity,
                              int delta, Entity *actor = nullptr,
                              double interactionRange = 4.5);
void containerUpdateOpenCount(World &world, const ResolvedContainerView &view,
                              int delta, Entity *actor = nullptr,
                              double interactionRange = 4.5);
void containerUpdateOpenCount(World &world, Pos pos, const BlockState &state,
                              int delta, Entity *actor = nullptr,
                              double interactionRange = 4.5);
void containerRecheckOpen(World &world, Pos pos, const BlockState &state);

// 大箱子连接方向判定及各类容器的放置方块状态计算辅助函数。
Direction chestConnectedDirection(const BlockState &state);
Pos chestConnectedBlockPos(Pos pos, const BlockState &state);
BlockState chestPlacementState(World &world, Pos pos, const BlockState &base,
                               Direction playerHorizontal, Direction clickedFace,
                               bool sneaking);
BlockState barrelPlacementState(const BlockState &base,
                                Direction primaryLookDir);
BlockState dispenserPlacementState(const BlockState &base,
                                   Direction primaryLookDir);
BlockState hopperPlacementState(World &world, Pos pos, const BlockState &base,
                                Direction clickedFace);

// 在 bindBlockBehaviours() 中绑定的原版 BlockBehaviour 回调。
void chestOnPlace(World &world, Pos pos, const BlockState &state,
                  const BlockState &oldState, bool movedByPiston);
void chestAffectRemoval(World &world, Pos pos, const BlockState &state,
                        bool movedByPiston);
BlockState chestUpdateShape(World &world, Pos pos, const BlockState &state,
                            Direction direction, Pos neighborPos,
                            const BlockState &neighbor);
void chestTick(World &world, Pos pos, const BlockState &state, Random &random);

void barrelOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool movedByPiston);
void barrelAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool movedByPiston);
void barrelTick(World &world, Pos pos, const BlockState &state,
                  Random &random);

bool shulkerBoxCanOpen(World &world, Pos pos, const BlockState &state);
VoxelShape shulkerBoxCollisionShape(World &world, Pos pos,
                                    const BlockState &state);
void shulkerBoxOnPlace(World &world, Pos pos, const BlockState &state,
                       const BlockState &oldState, bool movedByPiston);
void shulkerBoxAffectRemoval(World &world, Pos pos, const BlockState &state,
                             bool movedByPiston);

void dispenserOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston);
void dispenserAffectRemoval(World &world, Pos pos, const BlockState &state,
                            bool movedByPiston);
void dispenserNeighborChanged(World &world, Pos pos, const BlockState &state,
                              const BlockRef &source, bool movedByPiston);
void dispenserTick(World &world, Pos pos, const BlockState &state,
                  Random &random);
void dropperTick(World &world, Pos pos, const BlockState &state,
                  Random &random);

BlockState crafterPlacementState(World &world, Pos pos, const BlockState &base,
                                 Direction primaryLookDir,
                                 Direction playerHorizontal);
void crafterOnPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &oldState, bool movedByPiston);
void crafterSetPlacedBy(World &world, Pos pos, const BlockState &state);
void crafterAffectRemoval(World &world, Pos pos, const BlockState &state,
                          bool movedByPiston);
void crafterNeighborChanged(World &world, Pos pos, const BlockState &state,
                            const BlockRef &source, bool movedByPiston);
void crafterTick(World &world, Pos pos, const BlockState &state,
                 Random &random);
void crafterServerTick(World &world, Pos pos, const BlockState &state,
                       BlockEntity &be);

void hopperOnPlace(World &world, Pos pos, const BlockState &state,
                   const BlockState &oldState, bool movedByPiston);
void hopperAffectRemoval(World &world, Pos pos, const BlockState &state,
                         bool movedByPiston);
void hopperNeighborChanged(World &world, Pos pos, const BlockState &state,
                           const BlockRef &source, bool movedByPiston);
void hopperEntityInside(World &world, Pos pos, const BlockState &state,
                        Entity &entity);

void composterOnPlace(World &world, Pos pos, const BlockState &state,
                      const BlockState &oldState, bool movedByPiston);
void composterTick(World &world, Pos pos, const BlockState &state,
                  Random &random);
bool isCompostableItem(std::string_view itemId);
float composterChance(std::string_view itemId);

void brewingStandOnPlace(World &world, Pos pos, const BlockState &state,
                         const BlockState &oldState, bool movedByPiston);
void brewingStandAffectRemoval(World &world, Pos pos, const BlockState &state,
                               bool movedByPiston);

void furnaceOnPlace(World &world, Pos pos, const BlockState &state,
                    const BlockState &oldState, bool movedByPiston);
void furnaceAffectRemoval(World &world, Pos pos, const BlockState &state,
                          bool movedByPiston);
std::vector<std::string> getFurnaceRecipesToAwardAndPopExperience(
    World &world, AbstractFurnaceBlockEntity &furnace, Vec3 dropPos);
void awardFurnaceXpAndClear(World &world, AbstractFurnaceBlockEntity &furnace,
                            Vec3 dropPos);

// 供存档序列化与单元测试直接获取强类型容器方块实体的辅助函数。
std::shared_ptr<HopperBlockEntity> hopperEntityAt(const World &world, Pos pos);
std::shared_ptr<DispenserBlockEntity> dispenserEntityAt(const World &world,
                                                        Pos pos);
std::shared_ptr<ChestBlockEntity> chestEntityAt(const World &world, Pos pos);
std::shared_ptr<BarrelBlockEntity> barrelEntityAt(const World &world, Pos pos);
std::shared_ptr<ShulkerBoxBlockEntity> shulkerBoxEntityAt(const World &world,
                                                          Pos pos);
std::shared_ptr<BrewingStandBlockEntity> brewingStandEntityAt(const World &world,
                                                              Pos pos);
std::shared_ptr<AbstractFurnaceBlockEntity> furnaceEntityAt(const World &world,
                                                            Pos pos);
std::shared_ptr<CrafterBlockEntity> crafterEntityAt(const World &world,
                                                    Pos pos);

// 统一容器库存视图句柄：将单容器与双箱（CompoundContainer）封装为统一接口，供 GUI 与漏斗访问。
struct ContainerSlotRef {
  std::shared_ptr<ContainerBlockEntity> entity;
  int localSlot = 0;
};
struct ResolvedContainerView {
  std::shared_ptr<ContainerBlockEntity> first;
  std::shared_ptr<ContainerBlockEntity> second;
  int size() const {
    return (first ? first->containerSize() : 0) +
           (second ? second->containerSize() : 0);
  }
  bool valid() const { return first != nullptr; }
  const ItemStack &getItem(int index) const;
  void setItem(World &world, int index, const ItemStack &stack);
  void setChanged(World &world);
  std::vector<Pos> positions() const;
};
struct ContainerTickerSlot;
// Bounds entering/leaving a block can change which inventory a hopper sees.
// For an inventory change or registration only the current bounds are needed.
void wakeHoppersForContainer(World &world, const Aabb &bounds,
                             const Aabb *previous = nullptr);
void tickSingleContainerSlot(World &world, ContainerTickerSlot &slot,
                             std::int64_t now);
ResolvedContainerView resolveContainerView(World &world, Pos pos,
                                           bool ignoreBeingBlocked,
                                           bool unpackLoot = false,
                                           ServerPlayer *opener = nullptr);

} // namespace tuff
