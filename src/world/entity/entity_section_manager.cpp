#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/simulation/entity_tracking.hpp"
#include "tuff/simulation/entity_queries.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/level/world_observers.hpp"

#include "tuff/world/entity/entity_base.hpp"
#include "tuff/world/entity/vehicle/vehicle.hpp"
#include "tuff/world/block/entity/containers.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tuff {

namespace {
inline bool computeSimplePushTarget(const Entity &entity, bool isActive,
                                    bool isPushable) noexcept {
  return isActive && isPushable && !entity.isPlayer() && !entity.noPhysics &&
         !entity.isPassenger() && !entity.isVehicle() &&
         !entity.isVehicleEntity() && !entity.canBeCollidedWith() &&
         !entity.hasDynamicPushability();
}
} // namespace

#if TUFF_OPT_ITEM_MERGE_INDEX
// A section owns its index. Only slots are stored; the normal query still
// checks activity and the current AABB, and the item checks components/owner.
struct ItemMergeIndex {
  static constexpr std::size_t threshold = 10;
  struct Group {
    EntitySectionBucket::BitPlane all;
    EntitySectionBucket::BitPlane half;
  };
  phmap::flat_hash_map<const Item *, Group> groups;
  std::vector<const Item *> keys;

  void erase(std::size_t slot) noexcept {
    if (slot >= keys.size() || !keys[slot])
      return;
    auto it = groups.find(keys[slot]);
    it->second.all.setSparse(slot, false);
    it->second.half.setSparse(slot, false);
    if (it->second.all.empty())
      groups.erase(it);
    keys[slot] = nullptr;
  }

  void update(std::size_t slot, const ItemStack &stack) {
    if (slot >= keys.size())
      keys.resize(slot + 1);
    const Item *key = stack.empty() ? nullptr : stack.item();
    if (key != keys[slot]) {
      erase(slot);
      if (!key)
        return;
      keys[slot] = key;
      groups[key].all.setSparse(slot, true);
    }
    if (key)
      groups.at(key).half.setSparse(slot, stack.count <= stack.maxStackSize() / 2);
  }

  explicit ItemMergeIndex(const EntitySectionBucket &bucket) {
    for (std::size_t w = 0; w < bucket.wordCount(); ++w) {
      auto bits = bucket.item.wordAt(w);
      while (bits) {
        const auto slot = w * 64 + std::countr_zero(bits);
        update(slot, static_cast<ItemEntity *>(bucket.entities[slot])->item);
        bits &= bits - 1;
      }
    }
  }

  const EntitySectionBucket::BitPlane *candidates(const ItemStack &stack) const {
    auto it = groups.find(stack.item());
    if (it == groups.end())
      return nullptr;
    const int limit = stack.maxStackSize();
    // For limits > 64 a partial transfer can shrink the source mid-scan,
    // making a later, more-than-half-full neighbour eligible.
    return limit <= 64 && stack.count >= (limit + 1) / 2
               ? &it->second.half
               : &it->second.all;
  }
};

EntitySectionExtra<WorldEntitySpatialTraits>::EntitySectionExtra() = default;
EntitySectionExtra<WorldEntitySpatialTraits>::~EntitySectionExtra() = default;

void WorldEntitySpatialTraits::syncItem(ItemEntity &entity) {
  auto *bucket = entity.sectionBucket_;
  if (bucket && bucket->extra.itemMerges)
    bucket->extra.itemMerges->update(entity.entitySectionIndex, entity.item);
}
#endif

void EntitySectionManager::visitItemMergeCandidates(
    ItemEntity &source, const Aabb &box,
    bool (*visit)(ItemEntity &, ItemEntity &, World &)) {
  storage_.forEachAccessibleNonEmptySectionMut(box, [&](EntitySectionBucket &bucket) {
    if (bucket.item.empty())
      return true;
#if TUFF_OPT_ITEM_MERGE_INDEX
    auto &index = bucket.extra.itemMerges;
    if (!index && bucket.item.count > ItemMergeIndex::threshold)
      index = std::make_unique<ItemMergeIndex>(bucket);
    if (index) {
      auto *plane = index->candidates(source.item);
      if (!plane || plane->empty())
        return true;
    }
    // A visitor can remove the last member of a group, or even release the
    // index. Never retain a group pointer across a call to it.
    const auto match = [&](std::size_t word) -> std::uint64_t {
      if (!index)
        return bucket.item.wordAt(word);
      const auto *plane = index->candidates(source.item);
      return plane ? plane->wordAt(word) : 0;
    };
#else
    const auto match = [&](std::size_t word) { return bucket.item.wordAt(word); };
#endif
    auto candidate = [&](Entity &entity, const Aabb &) {
      return &entity == &source || entity.isRemoved() ||
             visit(source, static_cast<ItemEntity &>(entity), *world_);
    };
    return sim::query_detail::visitWords(bucket, box, match, candidate);
  });
}

void WorldEntitySpatialTraits::bindSlot(
    Entity &entity, std::uint64_t sectionKey,
    EntitySectionBucketOf<Entity, WorldEntitySpatialTraits> *bucket,
    std::uint32_t index) {
  entity.entitySection = sectionKey;
  entity.entitySectionIndex = index;
  entity.sectionBucket_ = bucket;
#if TUFF_OPT_ITEM_MERGE_INDEX
  if (bucket->extra.itemMerges && bucket->item.test(index))
    syncItem(static_cast<ItemEntity &>(entity));
#endif
}

void WorldEntitySpatialTraits::updateSlotIndex(Entity &entity,
                                               std::uint32_t index) noexcept {
  entity.entitySectionIndex = index;
#if TUFF_OPT_ITEM_MERGE_INDEX
  // Compaction changes slot numbers. Rebuild lazily on the next query.
  if (entity.sectionBucket_)
    entity.sectionBucket_->extra.itemMerges.reset();
#endif
}

void WorldEntitySpatialTraits::clearSlotIfMatches(
    Entity &entity,
    const EntitySectionBucketOf<Entity, WorldEntitySpatialTraits> *bucket)
    noexcept {
  if (entity.sectionBucket_ == bucket) {
#if TUFF_OPT_ITEM_MERGE_INDEX
    auto &index = entity.sectionBucket_->extra.itemMerges;
    if (index && bucket->item.test(entity.entitySectionIndex)) {
      if (bucket->item.count <= ItemMergeIndex::threshold + 1)
        index.reset();
      else
        index->erase(entity.entitySectionIndex);
    }
#endif
    entity.sectionBucket_ = nullptr;
    entity.entitySectionIndex = Entity::kInvalidSectionIndex;
  }
}

void WorldEntitySpatialTraits::clearSlot(Entity &entity) noexcept {
  entity.sectionBucket_ = nullptr;
  entity.entitySectionIndex = Entity::kInvalidSectionIndex;
}

std::uint32_t
WorldEntitySpatialTraits::slotIndex(const Entity &entity) noexcept {
  return entity.entitySectionIndex;
}

EntitySpatialState
WorldEntitySpatialTraits::captureState(const Entity &entity) {
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  EntitySpatialState state{};
  state.bounds = entity.boundingBox();
  state.posX = entity.position.x;
  state.posZ = entity.position.z;
  state.isActive = !entity.isRemoved();
  state.isPushable = entity.isPushable();
  state.isHardCollider = entity.canBeCollidedWith();
  state.isMinecart = entity.isMinecart();
  state.isItem = entity.isItemEntity();
  state.isSimplePushTarget =
      computeSimplePushTarget(entity, state.isActive, state.isPushable);
  const int pid = entity.type().protocolId;
  state.typeId =
      (pid >= 0 &&
       static_cast<std::size_t>(pid) < EntitySectionBucket::kMaxIndexedTypeId)
          ? static_cast<std::uint16_t>(pid)
          : EntitySectionBucket::kUnknownTypeId;
  return state;
}

template struct EntitySectionBucketOf<Entity, WorldEntitySpatialTraits>;
template class EntitySectionStorageOf<Entity, WorldEntitySpatialTraits>;

EntitySectionManager::~EntitySectionManager() {
  storage_.forEachTrackedEntity([this](Entity &entity) noexcept {
    if (entity.levelCallback_ == this)
      entity.levelCallback_ = nullptr;
    if (entity.sectionBucket_ != nullptr &&
        storage_.getSection(entity.entitySection) == entity.sectionBucket_) {
      entity.sectionBucket_ = nullptr;
      entity.entitySectionIndex = Entity::kInvalidSectionIndex;
    }
  });
}

bool EntitySectionManager::hasExplicitChunkVisibility(int chunkX,
                                                      int chunkZ) const noexcept {
  return storage_.hasExplicitChunkVisibility(chunkX, chunkZ);
}

EntitySectionVisibility
EntitySectionManager::chunkVisibility(int chunkX, int chunkZ) const noexcept {
  return storage_.chunkVisibility(chunkX, chunkZ);
}

bool EntitySectionManager::isChunkTickingForList(int chunkX,
                                                 int chunkZ) const noexcept {
  return storage_.isChunkTicking(chunkX, chunkZ);
}

void EntitySectionManager::syncChunkEntitiesTicking(
    int chunkX, int chunkZ, bool shouldTick, bool accessibilityChanged) {
  storage_.forEachSectionInChunkRange(
      chunkX, chunkX, chunkZ, chunkZ, [&](const EntitySectionBucket &bucket) {
        for (Entity *entity : bucket.entities) {
          if (!entity || entity->isRemoved())
            continue;
          // Matches PersistentEntitySectionManager.java:100-102, 157, 167:
          // always-ticking entities (Player) remain in EntityTickList regardless
          // of chunk section visibility.
          if (entity->isPlayer())
            continue;
          if (accessibilityChanged && world_)
            world_->setNavigationTracked(
                *entity, isEntitySectionAccessible(chunkVisibility(chunkX, chunkZ)));
          if (accessibilityChanged && world_ && entity->isContainerVehicle_)
            wakeHoppersForContainer(*world_, entity->boundingBox());
          if (shouldTick) {
            if (!tickList_.contains(entity->id))
              tickList_.add(entity);
          } else {
            tickList_.remove(entity->id);
          }
        }
      });
}

void EntitySectionManager::updateChunkVisibility(
    int chunkX, int chunkZ, EntitySectionVisibility visibility) {
  const bool wasAccessible = isEntitySectionAccessible(chunkVisibility(chunkX, chunkZ));
  storage_.setChunkVisibility(chunkX, chunkZ, visibility);
  syncChunkEntitiesTicking(chunkX, chunkZ,
                           visibility == EntitySectionVisibility::Ticking,
                           wasAccessible != isEntitySectionAccessible(visibility));
}

void EntitySectionManager::clearChunkVisibility(int chunkX, int chunkZ) {
  const bool wasAccessible = isEntitySectionAccessible(chunkVisibility(chunkX, chunkZ));
  if (storage_.clearChunkVisibility(chunkX, chunkZ))
    syncChunkEntitiesTicking(chunkX, chunkZ, true, !wasAccessible);
}

bool EntitySectionManager::setUuid(
    Entity &entity, const std::array<std::int32_t, 4> &uuid) {
  if (entity.uuid == uuid)
    return true;
  if (auto *index = entity.levelCallback_) {
    if (uuid == std::array<std::int32_t, 4>{} ||
        !index->entitiesByUuid_.emplace(uuid, entity.weak_from_this()).second)
      return false;
    index->entitiesByUuid_.erase(entity.uuid);
  }
  entity.uuid = uuid;
  return true;
}

void EntitySectionManager::notifyLeashChanged(const Entity &entity,
                                              const Entity *holder) const {
  if (world_ && world_->observers().entityLeashObserver)
    world_->observers().entityLeashObserver(entity.id, holder ? holder->id : 0);
}

std::shared_ptr<Entity> EntitySectionManager::findById(int id) const {
  const auto it = byId_.find(id);
  if (it == byId_.end())
    return {};
  auto entity = it->second.entity.lock();
  return entity && !entity->isRemoved() ? entity : nullptr;
}

std::shared_ptr<Entity> EntitySectionManager::findFirstByIdOrUuid(
    int id, const std::array<std::int32_t, 4> &uuid) const {
  auto first = id ? findById(id) : nullptr;
  if (first && first->uuid == uuid)
    return first;
  auto other = findByUuid(uuid);
  if (!other || other->isRemoved())
    return first;
  if (!first || byId_.at(other->id).order < byId_.at(first->id).order)
    return other;
  return first;
}

void EntitySectionManager::sortByRegistration(
    std::vector<std::shared_ptr<Entity>> &entities) const {
  const auto earlier = [this](const auto &a, const auto &b) {
    return byId_.at(a->id).order < byId_.at(b->id).order;
  };
  // A single dense section is usually already in insertion order.
  if (!std::is_sorted(entities.begin(), entities.end(), earlier))
    std::sort(entities.begin(), entities.end(), earlier);
}

std::vector<std::shared_ptr<Entity>>
EntitySectionManager::livingInBox(const Aabb &box) const {
  std::vector<std::shared_ptr<Entity>> hits;
  // The old AI scans included hidden sections. Use the column index without
  // the accessibility filter, and account for large mobs (e.g. resized slimes).
  const double r = maxLivingRadius_;
  storage_.forEachSectionInChunkRange(
      blockToSection(box.minX - r), blockToSection(box.maxX + r),
      blockToSection(box.minZ - r), blockToSection(box.maxZ + r),
      [&](const EntitySectionBucket &bucket) {
        for (std::size_t i = 0; i < bucket.entities.size(); ++i) {
          Entity *entity = bucket.entities[i];
          if (!entity || !bucket.boxes[i].intersects(box) ||
              !entity->isLiving() || entity->isRemoved())
            continue;
          if (auto owned = entity->weak_from_this().lock())
            hits.push_back(std::move(owned));
        }
      });
  sortByRegistration(hits);
  return hits;
}

void EntitySectionManager::unindex(Entity &entity) {
  byId_.erase(entity.id);
  entitiesByUuid_.erase(entity.uuid);
  if (entity.typeName() == "minecraft:ender_dragon")
    std::erase(dragonIds_, entity.id);
  else if (entity.typeName() == "minecraft:villager")
    std::erase(villagerIds_, entity.id);
}

bool EntitySectionManager::registerEntity(Entity &entity) {
  if (entity.isRemoved())
    return false;
  if (byId_.contains(entity.id) ||
      !entitiesByUuid_.emplace(entity.uuid, entity.weak_from_this()).second)
    return false;
  byId_.emplace(entity.id, IdEntry{entity.weak_from_this(), nextOrder_++});
  if (entity.isLiving())
    noteLivingWidth(entity.dimensions().width);
  if (entity.typeName() == "minecraft:ender_dragon")
    dragonIds_.push_back(entity.id);
  else if (entity.typeName() == "minecraft:villager")
    villagerIds_.push_back(entity.id);
  if (entity.sectionBucket_ != nullptr) {
    const std::uint64_t oldKey = entity.entitySection;
    storage_.removeFromBucket(entity, oldKey, entity.sectionBucket_);
    if (!entity.isPlayer()) {
      decrementChunkEntityCount(
          entityColumnKey(sectionKeyX(oldKey), sectionKeyZ(oldKey)));
    }
  }
  const std::uint64_t sectionKey = entitySectionKey(entity.position);
  const int chunkX = sectionKeyX(sectionKey);
  const int chunkZ = sectionKeyZ(sectionKey);
  storage_.addEntity(entity, sectionKey);
  entity.levelCallback_ = this;
  if (world_)
    world_->setNavigationTracked(
        entity, isEntitySectionAccessible(chunkVisibility(chunkX, chunkZ)));
  entity.isContainerVehicle_ =
      entity.isVehicleEntity() && dynamic_cast<ContainerEntity *>(&entity);
  if (entity.isContainerVehicle_)
    onContainerChanged(entity);
  if (!entity.isPlayer()) {
    ++entityCountsByChunk_[entityColumnKey(chunkX, chunkZ)];
  }
  // Matches PersistentEntitySectionManager.addEntity (lines 87-94):
  // always-ticking entities (players) and entities in TICKING sections join
  // EntityTickList; entities in TRACKED/HIDDEN sections do not.
  if (entity.isPlayer() || isChunkTickingForList(chunkX, chunkZ)) {
    tickList_.add(&entity);
  } else {
    tickList_.remove(entity.id);
  }
  return true;
}

void EntitySectionManager::onContainerChanged(const Entity &entity) {
  if (world_ && entity.sectionBucket_ && entity.sectionBucket_->isAccessible())
    wakeHoppersForContainer(*world_, entity.boundingBox());
}

// Called before overwriting the indexed box, even for a move inside a section.
// Only cells gained or lost by the box can change a hopper's candidate set.
void EntitySectionManager::onContainerMove(const Entity &entity,
                                            std::uint64_t newKey) {
  const auto *bucket = entity.sectionBucket_;
  const auto index = entity.entitySectionIndex;
  if (!world_ || !bucket || index >= bucket->entities.size() ||
      bucket->entities[index] != &entity)
    return;
  const Aabb &before = bucket->boxes[index];
  const Aabb after = entity.boundingBox();
  if (before.minX == after.minX && before.minY == after.minY &&
      before.minZ == after.minZ && before.maxX == after.maxX &&
      before.maxY == after.maxY && before.maxZ == after.maxZ)
    return;
  const bool wasVisible = bucket->isAccessible();
  const bool visible = newKey == entity.entitySection
      ? wasVisible
      : isEntitySectionAccessible(chunkVisibility(sectionKeyX(newKey),
                                                  sectionKeyZ(newKey)));
  if (visible)
    wakeHoppersForContainer(*world_, after, wasVisible ? &before : nullptr);
  else if (wasVisible)
    wakeHoppersForContainer(*world_, before);
}

void EntitySectionManager::onEntityMove(Entity &entity,
                                        std::uint64_t newSectionKey) {
  const std::uint64_t oldSectionKey = entity.entitySection;
  const bool hadBucket = entity.sectionBucket_ != nullptr;
  if (!sim::syncEntitySection(storage_, entity, entity.sectionBucket_,
                              oldSectionKey, newSectionKey))
    return;
  const int oldChunkX = sectionKeyX(oldSectionKey);
  const int oldChunkZ = sectionKeyZ(oldSectionKey);
  const int newChunkX = sectionKeyX(newSectionKey);
  const int newChunkZ = sectionKeyZ(newSectionKey);
  if (world_ && !entity.isRemoved() &&
      (!hadBucket || oldChunkX != newChunkX || oldChunkZ != newChunkZ))
    world_->setNavigationTracked(
        entity, isEntitySectionAccessible(chunkVisibility(newChunkX, newChunkZ)));
  if (!entity.isPlayer()) {
    if (!hadBucket) {
      ++entityCountsByChunk_[entityColumnKey(newChunkX, newChunkZ)];
    } else if (oldChunkX != newChunkX || oldChunkZ != newChunkZ) {
      decrementChunkEntityCount(entityColumnKey(oldChunkX, oldChunkZ));
      ++entityCountsByChunk_[entityColumnKey(newChunkX, newChunkZ)];
    }
    if (!entity.isRemoved() &&
        (!hadBucket || oldChunkX != newChunkX || oldChunkZ != newChunkZ)) {
      // Matches PersistentEntitySectionManager.Callback.updateStatus (lines 404-410).
      if (isChunkTickingForList(newChunkX, newChunkZ)) {
        if (!tickList_.contains(entity.id))
          tickList_.add(&entity);
      } else {
        tickList_.remove(entity.id);
      }
    }
  }
  if (world_ != nullptr && !entity.isRemoved())
    entity.onSectionChanged(*world_);
}

void EntitySectionManager::onEntityRemove(Entity &entity) {
  if (world_)
    world_->setNavigationTracked(entity, false);
  if (entity.isContainerVehicle_)
    onContainerChanged(entity);
  if (entity.sectionBucket_ != nullptr) {
    const std::uint64_t oldSectionKey = entity.entitySection;
    storage_.removeFromBucket(entity, oldSectionKey, entity.sectionBucket_);
    if (!entity.isPlayer()) {
      decrementChunkEntityCount(
          entityColumnKey(sectionKeyX(oldSectionKey), sectionKeyZ(oldSectionKey)));
    }
  }
  tickList_.remove(entity.id);
  unindex(entity);
  pendingEntitySweep_ = true;
  if (world_ != nullptr) {
    if (world_->observers().managedEntityMutationObserver && !entity.isPlayer()) {
      world_->observers().managedEntityMutationObserver(entity, entity.position,
                                                        true);
    }
    world_->notifyEntityRemoved(entity);
  }
}

void EntitySectionManager::detachEntity(Entity &entity) {
  if (world_)
    world_->setNavigationTracked(entity, false);
  if (entity.isContainerVehicle_)
    onContainerChanged(entity);
  entity.levelCallback_ = nullptr;
  if (entity.sectionBucket_ != nullptr) {
    const std::uint64_t oldSectionKey = entity.entitySection;
    storage_.removeFromBucket(entity, oldSectionKey, entity.sectionBucket_);
    if (!entity.isPlayer()) {
      decrementChunkEntityCount(
          entityColumnKey(sectionKeyX(oldSectionKey), sectionKeyZ(oldSectionKey)));
    }
  }
  tickList_.remove(entity.id);
  unindex(entity);
}

void EntitySectionManager::updateEntity(Entity &entity) {
  const std::uint64_t key = entitySectionKey(entity.position);
  if (entity.isContainerVehicle_)
    onContainerMove(entity, key);
  if (key == entity.entitySection && entity.sectionBucket_ != nullptr &&
      sim::refreshEntityPosition(*entity.sectionBucket_,
                                 entity.entitySectionIndex, entity)) {
    EntitySectionBucket &bucket = *entity.sectionBucket_;
    const std::size_t idx = entity.entitySectionIndex;
    const bool isActive = !entity.isRemoved();
    const bool isPushable = entity.isPushable();
    const bool isHardCollider = entity.canBeCollidedWith();
    storage_.setFlag(bucket, idx, EntitySectionFlag::Active, isActive);
    // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
    storage_.setFlag(bucket, idx, EntitySectionFlag::Pushable, isPushable);
    storage_.setFlag(bucket, idx, EntitySectionFlag::HardCollider,
                     isHardCollider);
    const bool isSimple =
        computeSimplePushTarget(entity, isActive, isPushable);
    bucket.simplePushTarget.set(idx, isSimple);
    return;
  }
  onEntityMove(entity, key);
}

void EntitySectionManager::syncEntityPushable(Entity &entity) noexcept {
  syncEntityPushState(entity);
}

void EntitySectionManager::syncEntityPushState(Entity &entity) noexcept {
  if (entity.isPlayer() && world_ != nullptr) {
    world_->onPlayerSpectatorChanged(entity);
  }
  if (entity.sectionBucket_ != nullptr &&
      entity.entitySectionIndex < entity.sectionBucket_->size()) {
    EntitySectionBucket &bucket = *entity.sectionBucket_;
    const std::size_t idx = entity.entitySectionIndex;
    if (bucket.entities[idx] != &entity)
      return;
    const bool isActive = bucket.active.test(idx);
    const bool isPushable = entity.isPushable();
    storage_.setFlag(bucket, idx, EntitySectionFlag::Pushable, isPushable);
    const bool isSimple =
        computeSimplePushTarget(entity, isActive, isPushable);
    bucket.simplePushTarget.set(idx, isSimple);
  }
}

void EntitySectionManager::syncEntityHardCollider(Entity &entity) noexcept {
  if (entity.sectionBucket_ != nullptr &&
      entity.entitySectionIndex < entity.sectionBucket_->size()) {
    EntitySectionBucket &bucket = *entity.sectionBucket_;
    const std::size_t idx = entity.entitySectionIndex;
    if (bucket.entities[idx] != &entity)
      return;
    storage_.setFlag(bucket, idx, EntitySectionFlag::HardCollider,
                     entity.canBeCollidedWith());
    const bool isActive = bucket.active.test(idx);
    const bool isPushable = bucket.pushable.test(idx);
    bucket.simplePushTarget.set(
        idx, computeSimplePushTarget(entity, isActive, isPushable));
  }
}

void EntitySectionManager::onPlayerMoved(Entity &entity) noexcept {
  if (world_ != nullptr)
    world_->onPlayerMoved(entity);
}

void EntitySectionManager::decrementChunkEntityCount(
    std::uint64_t chunkKey) noexcept {
  auto count = entityCountsByChunk_.find(chunkKey);
  if (count != entityCountsByChunk_.end() && --count->second == 0u)
    entityCountsByChunk_.erase(count);
}

} // namespace tuff
