#pragma once

#include "tuff/simulation/entity_spatial_index.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace tuff::sim {

// Keep the collision box and push coordinates in sync. A stale slot must
// never overwrite another entity after compaction.
template <class E, class Traits>
bool refreshEntityPosition(EntitySectionBucketOf<E, Traits> &bucket,
                           std::size_t index, const E &entity) {
  if (index >= bucket.entities.size() || bucket.entities[index] != &entity)
    return false;
  bucket.boxes[index] = entity.boundingBox();
  bucket.posXZ[index] = {entity.position.x, entity.position.z};
  return true;
}

// Supply the current binding and the destination computed from the new
// position. True means a new section binding, including first attachment.
// The host owns visibility, tick membership and section-change callbacks.
template <class E, class Traits>
bool syncEntitySection(EntitySectionStorageOf<E, Traits> &storage, E &entity,
                       EntitySectionBucketOf<E, Traits> *bucket,
                       std::uint64_t oldKey, std::uint64_t newKey) {
  if (bucket && oldKey == newKey) {
    if (refreshEntityPosition(*bucket, Traits::slotIndex(entity), entity))
      return false;
    const auto it = std::find(bucket->entities.begin(), bucket->entities.end(),
                              &entity);
    if (it != bucket->entities.end()) {
      const auto index = static_cast<std::uint32_t>(it - bucket->entities.begin());
      Traits::updateSlotIndex(entity, index);
      refreshEntityPosition(*bucket, index, entity);
      return false;
    }
  } else if (bucket) {
    storage.removeFromBucket(entity, oldKey, bucket);
  }
  storage.addEntity(entity, newKey);
  return true;
}

} // namespace tuff::sim
