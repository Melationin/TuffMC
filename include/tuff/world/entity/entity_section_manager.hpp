#pragma once
// 对齐原版 26.1 的实体区段存储、实体刻列表与实体生命周期管理器：
// - `EntitySectionBucket` / `EntitySectionStorage`：由 `entity_spatial_index.hpp` 提供的
//   独立 SoA 空间索引与 `WorldEntitySpatialTraits` 的绑定实例化。
// - `EntityTickList`：双缓冲写时复制（CoW）活跃实体刻列表（对应 `EntityTickList.java`）。
// - `EntitySectionManager`：实体回调载体（`onEntityMove` / `onEntityRemove`）、UUID 集合、
//   按区块计数与待清扫标记（对应 `PersistentEntitySectionManager.java`）。
#include "tuff/optimization_controls.hpp"
#include "tuff/simulation/entity_spatial_index.hpp"
#include "tuff/simulation/entity_tick_list.hpp"
#include "tuff/world/level/engine_types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace tuff {

class Entity;
class World;
class ItemEntity;
#if TUFF_OPT_ITEM_MERGE_INDEX
struct ItemMergeIndex;
struct WorldEntitySpatialTraits;

template <> struct EntitySectionExtra<WorldEntitySpatialTraits> {
  EntitySectionExtra();
  ~EntitySectionExtra();
  std::unique_ptr<ItemMergeIndex> itemMerges;
};
#endif

// `EntitySectionBucketOf` / `EntitySectionStorageOf` 对 `World` 实体 `Entity` 的零开销适配器。
// 实现于 `entity_section_manager.cpp` 中，并在该 TU 内对下方两个模板做显式实例化。
struct WorldEntitySpatialTraits {
  static void bindSlot(
      Entity &entity, std::uint64_t sectionKey,
      EntitySectionBucketOf<Entity, WorldEntitySpatialTraits> *bucket,
      std::uint32_t index);
#if TUFF_OPT_ITEM_MERGE_INDEX
  static void syncItem(ItemEntity &entity);
#endif
  static void updateSlotIndex(Entity &entity, std::uint32_t index) noexcept;
  static void clearSlotIfMatches(
      Entity &entity,
      const EntitySectionBucketOf<Entity, WorldEntitySpatialTraits> *bucket)
      noexcept;
  static void clearSlot(Entity &entity) noexcept;
  static std::uint32_t slotIndex(const Entity &entity) noexcept;
  static EntitySpatialState captureState(const Entity &entity);
};

using EntitySectionBucket =
    EntitySectionBucketOf<Entity, WorldEntitySpatialTraits>;
using EntitySectionStorage =
    EntitySectionStorageOf<Entity, WorldEntitySpatialTraits>;

extern template struct EntitySectionBucketOf<Entity, WorldEntitySpatialTraits>;
extern template class EntitySectionStorageOf<Entity, WorldEntitySpatialTraits>;

// 对应原版 `net.minecraft.world.level.entity.EntityTickList`：
// 双缓冲写时复制（CoW）有序活跃实体刻列表。保持插入顺序，支持 O(1) 增删；
// 迭代期间若发生增删，至多在首次变更时将活跃缓冲按链表顺序紧凑拷贝到备用缓冲并切换，
// 无增删的刻零拷贝。
using EntityTickList = EntityTickListOf<Entity>;

// 对应原版 `PersistentEntitySectionManager` 及其 `EntityInLevelCallback`：
// 由 `World` 通过 `std::unique_ptr` 持有，因此在 `World` 移动构造/赋值时地址保持稳定，
// 所有实体持有的 `levelCallback_` 指针无需逐个重写，仅需调用 `rebindWorld(this)`。
class EntitySectionManager {
public:
  explicit EntitySectionManager(World *world) noexcept : world_(world) {}
  ~EntitySectionManager();
  EntitySectionManager(const EntitySectionManager &) = delete;
  EntitySectionManager &operator=(const EntitySectionManager &) = delete;
  EntitySectionManager(EntitySectionManager &&) = delete;
  EntitySectionManager &operator=(EntitySectionManager &&) = delete;

  void rebindWorld(World *world) noexcept { world_ = world; }

  EntitySectionStorage &storage() noexcept { return storage_; }
  const EntitySectionStorage &storage() const noexcept { return storage_; }
  EntityTickList &tickList() noexcept { return tickList_; }
  const EntityTickList &tickList() const noexcept { return tickList_; }

  // Direct uuid writes are only valid before registration. Live NBT restores
  // must update the key and the entity together, including after a World move.
  static bool setUuid(Entity &entity, const std::array<std::int32_t, 4> &uuid);
  void notifyLeashChanged(const Entity &entity, const Entity *holder) const;

  bool hasUuid(const std::array<std::int32_t, 4> &uuid) const noexcept {
    return entitiesByUuid_.contains(uuid);
  }
  std::shared_ptr<Entity> findByUuid(const std::array<std::int32_t, 4> &uuid) const {
    auto it = entitiesByUuid_.find(uuid);
    return it == entitiesByUuid_.end() ? nullptr : it->second.lock();
  }
  // Unlike tickList(), this covers tracked and hidden entities as well.
  bool hasId(int id) const noexcept { return byId_.contains(id); }
  std::shared_ptr<Entity> findById(int id) const;
  std::shared_ptr<Entity> findFirstByIdOrUuid(
      int id, const std::array<std::int32_t, 4> &uuid) const;
  // Preserve World::entities insertion order, including fixed IDs and transfers.
  void sortByRegistration(std::vector<std::shared_ptr<Entity>> &entities) const;
  std::vector<std::shared_ptr<Entity>> livingInBox(const Aabb &box) const;
  void noteLivingWidth(double width) noexcept {
    if (width > maxLivingRadius_ * 2.0)
      maxLivingRadius_ = width * 0.5;
  }
  // These queries are dimension-wide even if the entity has moved from its bed
  // or crystal. Only maintain lists for the two types that need them.
  const std::vector<int> &dragonIds() const noexcept { return dragonIds_; }
  const std::vector<int> &villagerIds() const noexcept { return villagerIds_; }

  bool hasNonPlayerEntitiesInChunk(std::uint64_t chunkKey) const noexcept {
    return entityCountsByChunk_.contains(chunkKey);
  }

  // 对应 `PersistentEntitySectionManager.updateChunkStatus(ChunkPos, Visibility)`：
  // 显式更新区块实体可见性，并同步维护非玩家实体在 `tickList_` 中的进出（玩家 `isAlwaysTicking()` 豁免）。
  void updateChunkVisibility(int chunkX, int chunkZ,
                             EntitySectionVisibility visibility);
  void clearChunkVisibility(int chunkX, int chunkZ);
  bool hasExplicitChunkVisibility(int chunkX, int chunkZ) const noexcept;
  EntitySectionVisibility chunkVisibility(int chunkX,
                                          int chunkZ) const noexcept;
  bool isChunkTickingForList(int chunkX, int chunkZ) const noexcept;

  // 注册新实体（UUID 去重 + 加入空间区段 + 绑定 `levelCallback_` + 按可见性加入 `tickList_`）。
  // 返回 `false` 表示 UUID 已存在。
  bool registerEntity(Entity &entity);
  // 对应 `EntityInLevelCallback.onMove`：由 `Entity::setPos` 在跨区段位移时即时调用。
  void onEntityMove(Entity &entity, std::uint64_t newSectionKey);
  // 对应 `EntityInLevelCallback.onRemove`：由 `Entity::discard` 即时调用。
  void onEntityRemove(Entity &entity);
  // 脱离当前世界管理（跨维度传送、区块卸载、安装失败回滚）；不触发销毁观测器。
  void detachEntity(Entity &entity);
  // 同步可能绕过 `setPos` 直接改写 `position` 或动态标志位的实体状态。
  void updateEntity(Entity &entity);
  void syncEntityPushable(Entity &entity) noexcept;
  void syncEntityPushState(Entity &entity) noexcept;
  void syncEntityHardCollider(Entity &entity) noexcept;
  void onPlayerMoved(Entity &entity) noexcept;
  // Candidates remain in section/slot order. The visitor may merge or discard.
  void visitItemMergeCandidates(ItemEntity &source, const Aabb &box,
                                bool (*visit)(ItemEntity &, ItemEntity &, World &));
  void onContainerMove(const Entity &entity, std::uint64_t newSectionKey);
  void onContainerChanged(const Entity &entity);

  bool consumePendingSweep() noexcept {
    const bool pending = pendingEntitySweep_;
    pendingEntitySweep_ = false;
    return pending;
  }

private:
  void decrementChunkEntityCount(std::uint64_t chunkKey) noexcept;
  void syncChunkEntitiesTicking(int chunkX, int chunkZ, bool shouldTick,
                                bool accessibilityChanged);

  struct IdEntry {
    std::weak_ptr<Entity> entity;
    std::uint64_t order;
  };
  void unindex(Entity &entity);
  phmap::flat_hash_map<int, IdEntry> byId_;
  std::uint64_t nextOrder_ = 0;
  double maxLivingRadius_ = 2.0;
  std::vector<int> dragonIds_, villagerIds_;

  World *world_ = nullptr;
  EntitySectionStorage storage_;
  EntityTickList tickList_;
  phmap::flat_hash_map<std::array<std::int32_t, 4>, std::weak_ptr<Entity>,
                       EntityUuidHash> entitiesByUuid_;
  phmap::flat_hash_map<std::uint64_t, std::size_t, ChunkKeyHash>
      entityCountsByChunk_;
  bool pendingEntitySweep_ = false;
};

} // namespace tuff
