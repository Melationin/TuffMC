#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/level/world_observers.hpp"

#include "tuff/world/entity/entity_base.hpp"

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

void WorldEntitySpatialTraits::bindSlot(
    Entity &entity, std::uint64_t sectionKey,
    EntitySectionBucketOf<Entity, WorldEntitySpatialTraits> *bucket,
    std::uint32_t index) noexcept {
  entity.entitySection = sectionKey;
  entity.entitySectionIndex = index;
  entity.sectionBucket_ = bucket;
}

void WorldEntitySpatialTraits::updateSlotIndex(Entity &entity,
                                               std::uint32_t index) noexcept {
  entity.entitySectionIndex = index;
}

void WorldEntitySpatialTraits::clearSlotIfMatches(
    Entity &entity,
    const EntitySectionBucketOf<Entity, WorldEntitySpatialTraits> *bucket)
    noexcept {
  if (entity.sectionBucket_ == bucket) {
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

void EntitySectionManager::syncChunkEntitiesTicking(int chunkX, int chunkZ,
                                                    bool shouldTick) {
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
  storage_.setChunkVisibility(chunkX, chunkZ, visibility);
  syncChunkEntitiesTicking(chunkX, chunkZ,
                           visibility == EntitySectionVisibility::Ticking);
}

void EntitySectionManager::clearChunkVisibility(int chunkX, int chunkZ) {
  if (storage_.clearChunkVisibility(chunkX, chunkZ)) {
    syncChunkEntitiesTicking(chunkX, chunkZ, true);
  }
}

bool EntitySectionManager::registerEntity(Entity &entity) {
  if (entity.isRemoved())
    return false;
  if (!knownUuids_.insert(entity.uuid).second)
    return false;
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

void EntitySectionManager::onEntityMove(Entity &entity,
                                        std::uint64_t newSectionKey) {
  const std::uint64_t oldSectionKey = entity.entitySection;
  if (entity.sectionBucket_ != nullptr && oldSectionKey == newSectionKey) {
    if (entity.entitySectionIndex < entity.sectionBucket_->boxes.size()) {
      entity.sectionBucket_->boxes[entity.entitySectionIndex] =
          entity.boundingBox();
      entity.sectionBucket_->posXZ[entity.entitySectionIndex] = {
          entity.position.x, entity.position.z};
    }
    return;
  }
  const bool hadBucket = (entity.sectionBucket_ != nullptr);
  const int oldChunkX = sectionKeyX(oldSectionKey);
  const int oldChunkZ = sectionKeyZ(oldSectionKey);
  if (hadBucket)
    storage_.removeFromBucket(entity, oldSectionKey, entity.sectionBucket_);
  storage_.addEntity(entity, newSectionKey);
  const int newChunkX = sectionKeyX(newSectionKey);
  const int newChunkZ = sectionKeyZ(newSectionKey);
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
  if (entity.sectionBucket_ != nullptr) {
    const std::uint64_t oldSectionKey = entity.entitySection;
    storage_.removeFromBucket(entity, oldSectionKey, entity.sectionBucket_);
    if (!entity.isPlayer()) {
      decrementChunkEntityCount(
          entityColumnKey(sectionKeyX(oldSectionKey), sectionKeyZ(oldSectionKey)));
    }
  }
  tickList_.remove(entity.id);
  knownUuids_.erase(entity.uuid);
  pendingEntitySweep_ = true;
  if (world_ != nullptr) {
    if (world_->observers().managedEntityMutationObserver && !entity.isPlayer()) {
      world_->observers().managedEntityMutationObserver(entity.position, entity.position,
                                            entity.uuid, true);
    }
    world_->notifyEntityRemoved(entity);
  }
}

void EntitySectionManager::detachEntity(Entity &entity) {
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
  knownUuids_.erase(entity.uuid);
}

void EntitySectionManager::updateEntity(Entity &entity) {
  const std::uint64_t key = entitySectionKey(entity.position);
  if (key == entity.entitySection && entity.sectionBucket_ != nullptr &&
      entity.entitySectionIndex < entity.sectionBucket_->size() &&
      entity.sectionBucket_->entities[entity.entitySectionIndex] == &entity) {
    EntitySectionBucket &bucket = *entity.sectionBucket_;
    const std::size_t idx = entity.entitySectionIndex;
    const bool isActive = !entity.isRemoved();
    const bool isPushable = entity.isPushable();
    const bool isHardCollider = entity.canBeCollidedWith();
    bucket.boxes[idx] = entity.boundingBox();
    bucket.posXZ[idx] = {entity.position.x, entity.position.z};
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
