#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/level/world_observers.hpp"

#include "tuff/world/entity/entity.hpp"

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

void EntitySectionBucket::BitPlane::pushBack(bool value, std::size_t oldSize) {
  if (oldSize < 64u) {
    if (value) {
      inlineWord |= (1ull << oldSize);
      ++count;
    }
    return;
  }
  if (overflowWords.empty()) {
    overflowWords.push_back(inlineWord);
    overflowWords.push_back(0ull);
    inlineWord = 0;
  }
  const std::size_t wordIdx = oldSize >> 6u;
  const std::size_t bitIdx = oldSize & 63u;
  if (wordIdx >= overflowWords.size())
    overflowWords.resize(wordIdx + 1u, 0ull);
  if (value) {
    overflowWords[wordIdx] |= (1ull << bitIdx);
    ++count;
  }
}

EntitySectionBucket::~EntitySectionBucket() {
  for (Entity *entity : entities) {
    if (entity && entity->sectionBucket_ == this) {
      entity->sectionBucket_ = nullptr;
      entity->entitySectionIndex = Entity::kInvalidSectionIndex;
    }
  }
}

void EntitySectionBucket::append(Entity &entity, const Aabb &box, double posX,
                                 double posZ, bool isActive, bool isPushable,
                                 bool isHardCollider, bool isMinecart,
                                 bool isItem, bool isSimplePushTarget,
                                 std::uint16_t typeId) {
  const std::size_t oldSize = entities.size();
  entities.push_back(&entity);
  boxes.push_back(box);
  posXZ.push_back(PosXZ{posX, posZ});
  typeIds.push_back(typeId);
  active.pushBack(isActive, oldSize);
  pushable.pushBack(isPushable, oldSize);
  hardCollider.pushBack(isHardCollider, oldSize);
  minecart.pushBack(isMinecart, oldSize);
  item.pushBack(isItem, oldSize);
  simplePushTarget.pushBack(isSimplePushTarget, oldSize);
  if (isActive && typeId < kMaxIndexedTypeId) {
    auto it = std::lower_bound(
        typePlanes.begin(), typePlanes.end(), typeId,
        [](const TypePlane &tp, std::uint16_t key) { return tp.typeId < key; });
    if (it != typePlanes.end() && it->typeId == typeId) {
      it->bits.setSparse(oldSize, true);
    } else {
      typePlanes.insert(it,
                        TypePlane{typeId, BitPlane::makeWithSingleBit(oldSize)});
    }
    typeMask[typeId >> 6u] |= (1ull << (typeId & 63u));
  }
}

void EntitySectionBucket::clear() noexcept {
  entities.clear();
  boxes.clear();
  posXZ.clear();
  typeIds.clear();
  typeMask.fill(0ull);
  typePlanes.clear();
  active.clear();
  pushable.clear();
  hardCollider.clear();
  minecart.clear();
  item.clear();
  simplePushTarget.clear();
}

void EntitySectionBucket::setTypeActive(std::size_t idx, bool value) {
  if (idx >= typeIds.size())
    return;
  const std::uint16_t tid = typeIds[idx];
  if (tid >= kMaxIndexedTypeId)
    return;
  auto it = std::lower_bound(
      typePlanes.begin(), typePlanes.end(), tid,
      [](const TypePlane &tp, std::uint16_t key) { return tp.typeId < key; });
  if (value) {
    if (it != typePlanes.end() && it->typeId == tid) {
      it->bits.setSparse(idx, true);
    } else {
      typePlanes.insert(it, TypePlane{tid, BitPlane::makeWithSingleBit(idx)});
    }
    typeMask[tid >> 6u] |= (1ull << (tid & 63u));
  } else {
    if (it != typePlanes.end() && it->typeId == tid) {
      it->bits.setSparse(idx, false);
      if (it->bits.empty()) {
        // 仅清除 `typeMask` 并留作墓碑，不立即删除/释放也不破坏 `typePlanes` 有序性；
        // 后续同类实体再进入可直接复用，或由定期压缩统一回收。
        typeMask[tid >> 6u] &= ~(1ull << (tid & 63u));
      }
    }
  }
}

void EntitySectionBucket::eraseAt(std::size_t idx) {
  const std::size_t oldSize = entities.size();
  if (idx >= oldSize)
    return;
  Entity *removed = entities[idx];
  if (removed && removed->sectionBucket_ == this) {
    removed->sectionBucket_ = nullptr;
    removed->entitySectionIndex = Entity::kInvalidSectionIndex;
  }
  setTypeActive(idx, false);
  entities[idx] = nullptr;
  typeIds[idx] = kUnknownTypeId;
  active.set(idx, false);
  pushable.set(idx, false);
  hardCollider.set(idx, false);
  minecart.set(idx, false);
  item.set(idx, false);
  simplePushTarget.set(idx, false);

  if (active.empty()) {
    clear();
    return;
  }
  if (idx + 1u == oldSize) {
    while (!entities.empty() && entities.back() == nullptr) {
      entities.pop_back();
      boxes.pop_back();
      posXZ.pop_back();
      typeIds.pop_back();
    }
    const std::size_t newSize = entities.size();
    active.trimTo(newSize);
    pushable.trimTo(newSize);
    hardCollider.trimTo(newSize);
    minecart.trimTo(newSize);
    item.trimTo(newSize);
    simplePushTarget.trimTo(newSize);
    for (auto &tp : typePlanes) {
      if (!tp.bits.empty())
        tp.bits.trimTo(newSize);
    }
  }
  const std::size_t curSize = entities.size();
  if (curSize >= 64u &&
      static_cast<std::size_t>(active.count) * 2u <= curSize) {
    compact();
  }
}

void EntitySectionBucket::compact() {
  const std::size_t oldSize = entities.size();
  const std::size_t live = active.count;
  if (live == 0u) {
    clear();
    return;
  }
  if (live == oldSize)
    return;

  const bool useOverflow = (live > 64u);
  const std::size_t newWords = (live + 63u) >> 6u;
  auto initPlane = [&](BitPlane &dst) {
    dst.inlineWord = 0ull;
    dst.overflowWords.clear();
    if (useOverflow)
      dst.overflowWords.assign(newWords, 0ull);
    dst.count = 0u;
  };

  BitPlane newPushable;
  BitPlane newHardCollider;
  BitPlane newMinecart;
  BitPlane newItem;
  BitPlane newSimplePushTarget;
  initPlane(newPushable);
  initPlane(newHardCollider);
  initPlane(newMinecart);
  initPlane(newItem);
  initPlane(newSimplePushTarget);

  const bool anyPushable = !pushable.empty();
  const bool anyHardCollider = !hardCollider.empty();
  const bool anyMinecart = !minecart.empty();
  const bool anyItem = !item.empty();
  const bool anySimplePushTarget = !simplePushTarget.empty();

  std::size_t writeIdx = 0;
  const std::size_t oldWords = (oldSize + 63u) >> 6u;
  for (std::size_t w = 0; w < oldWords; ++w) {
    std::uint64_t word = active.wordAt(w);
    while (word != 0ull) {
      const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
      word &= (word - 1ull);
      const std::size_t readIdx = (w << 6u) | bit;
      Entity *e = entities[readIdx];
      if (!e)
        continue;
      if (writeIdx != readIdx) {
        entities[writeIdx] = e;
        boxes[writeIdx] = boxes[readIdx];
        posXZ[writeIdx] = posXZ[readIdx];
        typeIds[writeIdx] = typeIds[readIdx];
        e->entitySectionIndex = static_cast<std::uint32_t>(writeIdx);
      }
      if (anyPushable && pushable.test(readIdx))
        newPushable.set(writeIdx, true);
      if (anyHardCollider && hardCollider.test(readIdx))
        newHardCollider.set(writeIdx, true);
      if (anyMinecart && minecart.test(readIdx))
        newMinecart.set(writeIdx, true);
      if (anyItem && item.test(readIdx))
        newItem.set(writeIdx, true);
      if (anySimplePushTarget && simplePushTarget.test(readIdx))
        newSimplePushTarget.set(writeIdx, true);
      ++writeIdx;
    }
  }

  if (writeIdx == 0u) {
    clear();
    return;
  }

  entities.resize(writeIdx);
  boxes.resize(writeIdx);
  posXZ.resize(writeIdx);
  typeIds.resize(writeIdx);

  typeMask.fill(0ull);
  typePlanes.clear();
  std::uint16_t lastTid = kUnknownTypeId;
  std::size_t lastPlaneIdx = 0;
  for (std::size_t i = 0; i < writeIdx; ++i) {
    const std::uint16_t tid = typeIds[i];
    if (tid >= kMaxIndexedTypeId)
      continue;
    if (tid == lastTid) {
      typePlanes[lastPlaneIdx].bits.setSparse(i, true);
      continue;
    }
    typeMask[tid >> 6u] |= (1ull << (tid & 63u));
    auto it = std::lower_bound(
        typePlanes.begin(), typePlanes.end(), tid,
        [](const TypePlane &tp, std::uint16_t key) { return tp.typeId < key; });
    if (it == typePlanes.end() || it->typeId != tid) {
      it = typePlanes.insert(it, TypePlane{tid, BitPlane::makeWithSingleBit(i)});
    } else {
      it->bits.setSparse(i, true);
    }
    lastTid = tid;
    lastPlaneIdx = static_cast<std::size_t>(it - typePlanes.begin());
  }

  active.inlineWord = 0ull;
  active.overflowWords.clear();
  active.count = static_cast<std::uint32_t>(writeIdx);
  if (writeIdx > 0u) {
    if (writeIdx <= 64u) {
      active.inlineWord = (writeIdx == 64u)
                              ? ~std::uint64_t{0}
                              : ((std::uint64_t{1} << writeIdx) - 1ull);
    } else {
      const std::size_t activeWords = (writeIdx + 63u) >> 6u;
      active.overflowWords.assign(activeWords, ~std::uint64_t{0});
      const std::size_t rem = writeIdx & 63u;
      if (rem != 0u)
        active.overflowWords.back() = (std::uint64_t{1} << rem) - 1ull;
    }
  }

  if (useOverflow && writeIdx <= 64u) {
    newPushable.trimTo(writeIdx);
    newHardCollider.trimTo(writeIdx);
    newMinecart.trimTo(writeIdx);
    newItem.trimTo(writeIdx);
    newSimplePushTarget.trimTo(writeIdx);
  }
  pushable = std::move(newPushable);
  hardCollider = std::move(newHardCollider);
  minecart = std::move(newMinecart);
  item = std::move(newItem);
  simplePushTarget = std::move(newSimplePushTarget);
}

bool EntitySectionBucket::compactTypePlanes() {
  bool changed = false;
  std::size_t writeIdx = 0;
  const std::size_t curSize = entities.size();
  for (std::size_t i = 0; i < typePlanes.size(); ++i) {
    if (typePlanes[i].bits.empty()) {
      changed = true;
      continue;
    }
    typePlanes[i].bits.trimTo(curSize);
    if (writeIdx != i)
      typePlanes[writeIdx] = std::move(typePlanes[i]);
    ++writeIdx;
  }
  if (writeIdx < typePlanes.size())
    typePlanes.resize(writeIdx);
  if (typePlanes.capacity() >= 16u &&
      typePlanes.size() * 4u <= typePlanes.capacity()) {
    typePlanes.shrink_to_fit();
    changed = true;
  }
  return changed;
}

bool EntitySectionBucket::shrinkExcessCapacity() {
  bool shrunk = false;
  if (entities.capacity() >= 128u &&
      entities.size() * 4u <= entities.capacity()) {
    entities.shrink_to_fit();
    boxes.shrink_to_fit();
    posXZ.shrink_to_fit();
    typeIds.shrink_to_fit();
    shrunk = true;
  }
  auto shrinkPlane = [&](BitPlane &bp) {
    if (bp.overflowWords.capacity() >= 16u &&
        bp.overflowWords.size() * 4u <= bp.overflowWords.capacity()) {
      bp.overflowWords.shrink_to_fit();
      shrunk = true;
    }
  };
  shrinkPlane(active);
  shrinkPlane(pushable);
  shrinkPlane(hardCollider);
  shrinkPlane(minecart);
  shrinkPlane(item);
  shrinkPlane(simplePushTarget);
  if (typePlanes.capacity() >= 16u &&
      typePlanes.size() * 4u <= typePlanes.capacity()) {
    typePlanes.shrink_to_fit();
    shrunk = true;
  }
  for (auto &tp : typePlanes)
    shrinkPlane(tp.bits);
  return shrunk;
}

void EntityTickList::Buffer::copyFrom(const Buffer &src) {
  clear();
  const std::size_t count = src.idToSlot.size();
  if (count == 0u)
    return;
  slots.reserve(count);
  idToSlot.reserve(count);
  std::int32_t newIdx = 0;
  for (std::int32_t idx = src.head; idx != kNone;) {
    const Slot &s = src.slots[static_cast<std::size_t>(idx)];
    const std::int32_t prev = (newIdx == 0) ? kNone : (newIdx - 1);
    const std::int32_t next = (s.next == kNone) ? kNone : (newIdx + 1);
    slots.push_back(Slot{s.entity, prev, next});
    idToSlot.emplace(s.entity->id, static_cast<std::uint32_t>(newIdx));
    ++newIdx;
    idx = s.next;
  }
  head = 0;
  tail = newIdx - 1;
}

void EntityTickList::Buffer::put(int entityId, Entity *entity) {
  auto it = idToSlot.find(entityId);
  if (it != idToSlot.end()) {
    slots[it->second].entity = entity;
    return;
  }
  std::int32_t idx = kNone;
  if (freeHead != kNone) {
    idx = freeHead;
    freeHead = slots[static_cast<std::size_t>(idx)].next;
    slots[static_cast<std::size_t>(idx)] = Slot{entity, tail, kNone};
  } else {
    idx = static_cast<std::int32_t>(slots.size());
    slots.push_back(Slot{entity, tail, kNone});
  }
  if (tail != kNone)
    slots[static_cast<std::size_t>(tail)].next = idx;
  else
    head = idx;
  tail = idx;
  idToSlot.emplace(entityId, static_cast<std::uint32_t>(idx));
}

void EntityTickList::Buffer::erase(int entityId) {
  auto it = idToSlot.find(entityId);
  if (it == idToSlot.end())
    return;
  const std::int32_t idx = static_cast<std::int32_t>(it->second);
  idToSlot.erase(it);
  Slot &slot = slots[static_cast<std::size_t>(idx)];
  if (slot.prev != kNone)
    slots[static_cast<std::size_t>(slot.prev)].next = slot.next;
  else
    head = slot.next;
  if (slot.next != kNone)
    slots[static_cast<std::size_t>(slot.next)].prev = slot.prev;
  else
    tail = slot.prev;
  slot.entity = nullptr;
  slot.prev = kNone;
  slot.next = freeHead;
  freeHead = idx;
}

void EntityTickList::ensureActiveIsNotIterated() {
  if (iterated_ == active_) {
    passive_->copyFrom(*active_);
    std::swap(active_, passive_);
  }
}

void EntityTickList::add(Entity *entity) {
  if (!entity)
    return;
  ensureActiveIsNotIterated();
  active_->put(entity->id, entity);
}

void EntityTickList::remove(int entityId) {
  if (!active_->idToSlot.contains(entityId))
    return;
  ensureActiveIsNotIterated();
  active_->erase(entityId);
}

void EntityTickList::clear() noexcept {
  buffers_[0].clear();
  buffers_[1].clear();
  active_ = &buffers_[0];
  passive_ = &buffers_[1];
  iterated_ = nullptr;
}

EntitySectionStorage::~EntitySectionStorage() = default;

EntitySectionBucket &
EntitySectionStorage::getOrCreateSection(std::uint64_t key) {
  auto [it, inserted] = sections_.try_emplace(key);
  if (inserted || !it->second) {
    it->second = std::make_unique<EntitySectionBucket>();
    const int sx = sectionKeyX(key);
    const int sy = sectionKeyY(key);
    const int sz = sectionKeyZ(key);
    it->second->visibility = chunkVisibility(sx, sz);
    sectionIds_.insert(key);
    if (sy >= kMinMaskSectionY && sy <= kMaxMaskSectionY) {
      const std::uint64_t colKey = entityColumnKey(sx, sz);
      columnYMask_[colKey] |=
          (std::uint64_t{1} << static_cast<unsigned>(sy - kMinMaskSectionY));
    } else {
      ++outOfRangeYCount_;
    }
  }
  return *it->second;
}

void EntitySectionStorage::addEntity(Entity &entity,
                                     std::uint64_t sectionKey) {
  EntitySectionBucket &bucket = getOrCreateSection(sectionKey);
  const std::size_t index = bucket.size();
  // TODO(perf): 高频热路径后续可评估无虚调用/静态标签或分桶批处理优化
  const bool isActive = !entity.isRemoved();
  const bool isPushable = entity.isPushable();
  const bool isHardCollider = entity.canBeCollidedWith();
  const bool isSimplePushTarget =
      computeSimplePushTarget(entity, isActive, isPushable);
  const int pid = entity.type().protocolId;
  const std::uint16_t typeId =
      (pid >= 0 &&
       static_cast<std::size_t>(pid) < EntitySectionBucket::kMaxIndexedTypeId)
          ? static_cast<std::uint16_t>(pid)
          : EntitySectionBucket::kUnknownTypeId;
  bucket.append(entity, entity.boundingBox(), entity.position.x,
                entity.position.z, isActive, isPushable, isHardCollider,
                entity.isMinecart(), entity.isItemEntity(),
                isSimplePushTarget, typeId);
  if (isActive && typeId < EntitySectionBucket::kMaxIndexedTypeId)
    ++totalByType_[typeId];
  if (isPushable)
    ++totalPushables_;
  if (isHardCollider)
    ++totalHardColliders_;
  entity.entitySection = sectionKey;
  entity.entitySectionIndex = static_cast<std::uint32_t>(index);
  entity.sectionBucket_ = &bucket;
}

void EntitySectionStorage::removeFromBucket(Entity &entity,
                                            std::uint64_t sectionKey,
                                            EntitySectionBucket *bucket) {
  if (!bucket) {
    entity.sectionBucket_ = nullptr;
    entity.entitySectionIndex = Entity::kInvalidSectionIndex;
    return;
  }
  std::size_t idx = entity.entitySectionIndex;
  if (idx >= bucket->entities.size() || bucket->entities[idx] != &entity) {
    auto found =
        std::find(bucket->entities.begin(), bucket->entities.end(), &entity);
    if (found == bucket->entities.end()) {
      entity.sectionBucket_ = nullptr;
      entity.entitySectionIndex = Entity::kInvalidSectionIndex;
      return;
    }
    idx = static_cast<std::size_t>(found - bucket->entities.begin());
  }
  const bool wasActive = bucket->active.test(idx);
  const std::uint16_t wasTypeId =
      idx < bucket->typeIds.size() ? bucket->typeIds[idx]
                                   : EntitySectionBucket::kUnknownTypeId;
  const bool wasPushable = bucket->pushable.test(idx);
  const bool wasHardCollider = bucket->hardCollider.test(idx);
  bucket->eraseAt(idx);
  if (wasActive && wasTypeId < EntitySectionBucket::kMaxIndexedTypeId &&
      totalByType_[wasTypeId] > 0u) {
    --totalByType_[wasTypeId];
  }
  if (wasPushable && totalPushables_ > 0u)
    --totalPushables_;
  if (wasHardCollider && totalHardColliders_ > 0u)
    --totalHardColliders_;
  if (bucket->empty())
    removeSection(sectionKey);
}

void EntitySectionStorage::removeSection(std::uint64_t sectionKey) {
  auto it = sections_.find(sectionKey);
  if (it == sections_.end())
    return;
  sections_.erase(it);
  sectionIds_.erase(sectionKey);
  const int sy = sectionKeyY(sectionKey);
  if (sy >= kMinMaskSectionY && sy <= kMaxMaskSectionY) {
    const std::uint64_t colKey =
        entityColumnKey(sectionKeyX(sectionKey), sectionKeyZ(sectionKey));
    auto colIt = columnYMask_.find(colKey);
    if (colIt != columnYMask_.end()) {
      colIt->second &=
          ~(std::uint64_t{1} << static_cast<unsigned>(sy - kMinMaskSectionY));
      if (colIt->second == 0ull)
        columnYMask_.erase(colIt);
    }
  } else if (outOfRangeYCount_ > 0u) {
    --outOfRangeYCount_;
  }
}

void EntitySectionStorage::setFlag(EntitySectionBucket &bucket, std::size_t idx,
                                   EntitySectionFlag flag,
                                   bool value) noexcept {
  if (!bucket.setFlag(idx, flag, value))
    return;
  if (flag == EntitySectionFlag::Active) {
    const std::uint16_t tid =
        idx < bucket.typeIds.size() ? bucket.typeIds[idx]
                                    : EntitySectionBucket::kUnknownTypeId;
    bucket.setTypeActive(idx, value);
    if (tid < EntitySectionBucket::kMaxIndexedTypeId) {
      if (value)
        ++totalByType_[tid];
      else if (totalByType_[tid] > 0u)
        --totalByType_[tid];
    }
  } else if (flag == EntitySectionFlag::Pushable) {
    if (value)
      ++totalPushables_;
    else if (totalPushables_ > 0u)
      --totalPushables_;
  } else if (flag == EntitySectionFlag::HardCollider) {
    if (value)
      ++totalHardColliders_;
    else if (totalHardColliders_ > 0u)
      --totalHardColliders_;
  }
}

void EntitySectionStorage::setChunkVisibility(
    int chunkX, int chunkZ, EntitySectionVisibility visibility) {
  chunkVisibility_[entityColumnKey(chunkX, chunkZ)] = visibility;
  if (sections_.empty())
    return;
  if (outOfRangeYCount_ == 0u) {
    const auto colIt = columnYMask_.find(entityColumnKey(chunkX, chunkZ));
    if (colIt == columnYMask_.end())
      return;
    std::uint64_t bits = std::rotr(colIt->second, 32);
    while (bits != 0ull) {
      const unsigned r = static_cast<unsigned>(std::countr_zero(bits));
      bits &= (bits - 1ull);
      const int y = (r < 32u) ? static_cast<int>(r) : static_cast<int>(r) - 64;
      const auto secIt = sections_.find(sectionPosKey(chunkX, y, chunkZ));
      if (secIt != sections_.end() && secIt->second)
        secIt->second->visibility = visibility;
    }
    return;
  }
  const std::uint64_t lowest = sectionPosKey(chunkX, 0, chunkZ);
  const std::uint64_t highest = sectionPosKey(chunkX, -1, chunkZ);
  for (auto it = sectionIds_.lower_bound(lowest);
       it != sectionIds_.end() && *it <= highest; ++it) {
    const auto secIt = sections_.find(*it);
    if (secIt != sections_.end() && secIt->second)
      secIt->second->visibility = visibility;
  }
}

bool EntitySectionStorage::clearChunkVisibility(int chunkX, int chunkZ) {
  if (chunkVisibility_.erase(entityColumnKey(chunkX, chunkZ)) == 0u)
    return false;
  if (sections_.empty())
    return true;
  if (outOfRangeYCount_ == 0u) {
    const auto colIt = columnYMask_.find(entityColumnKey(chunkX, chunkZ));
    if (colIt != columnYMask_.end()) {
      std::uint64_t bits = std::rotr(colIt->second, 32);
      while (bits != 0ull) {
        const unsigned r = static_cast<unsigned>(std::countr_zero(bits));
        bits &= (bits - 1ull);
        const int y =
            (r < 32u) ? static_cast<int>(r) : static_cast<int>(r) - 64;
        const auto secIt = sections_.find(sectionPosKey(chunkX, y, chunkZ));
        if (secIt != sections_.end() && secIt->second)
          secIt->second->visibility = EntitySectionVisibility::Ticking;
      }
    }
    return true;
  }
  const std::uint64_t lowest = sectionPosKey(chunkX, 0, chunkZ);
  const std::uint64_t highest = sectionPosKey(chunkX, -1, chunkZ);
  for (auto it = sectionIds_.lower_bound(lowest);
       it != sectionIds_.end() && *it <= highest; ++it) {
    const auto secIt = sections_.find(*it);
    if (secIt != sections_.end() && secIt->second)
      secIt->second->visibility = EntitySectionVisibility::Ticking;
  }
  return true;
}

bool EntitySectionStorage::hasExplicitChunkVisibility(
    int chunkX, int chunkZ) const noexcept {
  return chunkVisibility_.contains(entityColumnKey(chunkX, chunkZ));
}

EntitySectionVisibility
EntitySectionStorage::chunkVisibility(int chunkX, int chunkZ) const noexcept {
  const auto it = chunkVisibility_.find(entityColumnKey(chunkX, chunkZ));
  if (it != chunkVisibility_.end())
    return it->second;
  return EntitySectionVisibility::Ticking;
}

bool EntitySectionStorage::isChunkTicking(int chunkX,
                                          int chunkZ) const noexcept {
  const auto it = chunkVisibility_.find(entityColumnKey(chunkX, chunkZ));
  if (it != chunkVisibility_.end())
    return it->second == EntitySectionVisibility::Ticking;
  return true;
}

bool EntitySectionStorage::compactPeriodic() {
  bool compactedAny = false;
  for (auto &[key, bucketPtr] : sections_) {
    (void)key;
    if (!bucketPtr)
      continue;
    EntitySectionBucket &bucket = *bucketPtr;
    const std::size_t totalSlots = bucket.size();
    const std::size_t liveSlots = bucket.liveCount();
    const std::size_t deadSlots =
        totalSlots > liveSlots ? (totalSlots - liveSlots) : 0u;
    if (deadSlots > 0u && deadSlots * 10u >= totalSlots) {
      bucket.compact();
      compactedAny = true;
    } else if (bucket.hasDeadTypePlanes()) {
      if (bucket.compactTypePlanes())
        compactedAny = true;
    }
    if (bucket.shrinkExcessCapacity())
      compactedAny = true;
  }
  return compactedAny;
}

void EntitySectionStorage::detachAllEntities(
    EntitySectionManager *owner) noexcept {
  for (auto &[key, bucket] : sections_) {
    (void)key;
    if (!bucket)
      continue;
    for (Entity *entity : bucket->entities) {
      if (!entity)
        continue;
      if (entity->levelCallback_ == owner)
        entity->levelCallback_ = nullptr;
      if (entity->sectionBucket_ == bucket.get()) {
        entity->sectionBucket_ = nullptr;
        entity->entitySectionIndex = Entity::kInvalidSectionIndex;
      }
    }
  }
}

EntitySectionManager::~EntitySectionManager() {
  storage_.detachAllEntities(this);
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
