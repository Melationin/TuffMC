#pragma once

#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/simulation/entity_spatial_index.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <vector>

namespace tuff::sim {

// Read-only collection. The host predicate must not mutate the index.
template <class E, class Traits, class Accept>
std::vector<E *> entitiesIn(const EntitySectionStorageOf<E, Traits> &storage,
                            const Aabb &box, Accept &&accept) {
  std::vector<E *> result;
  storage.forEachAccessibleNonEmptySection(box, [&](const auto &bucket) {
    if (bucket.active.empty())
      return;
    const auto append = [&](std::size_t i) {
      if (bucket.boxes[i].intersects(box) && accept(*bucket.entities[i]))
        result.push_back(bucket.entities[i]);
    };
    const auto size = bucket.entities.size();
    if (bucket.active.count == size) {
      for (std::size_t i = 0; i < size; ++i)
        append(i);
      return;
    }
    for (std::size_t w = 0; w < bucket.wordCount(); ++w) {
      auto word = bucket.active.wordAt(w);
      while (word) {
        append(w * 64 + std::countr_zero(word));
        word &= word - 1;
      }
    }
  });
  return result;
}

namespace query_detail {

// Section storage defers compaction during visits. A callback can remove a
// later hit or grow the vectors. Keep only indices and bit values across it.
template <class Bucket, class MatchWord, class Visit>
bool visitWords(const Bucket &bucket, const Aabb &box, MatchWord match,
                Visit &visit) {
  const auto size = bucket.entities.size();
  const auto words = bucket.wordCount();
  for (std::size_t w = 0; w < words; ++w) {
    auto word = bucket.active.wordAt(w);
    if (!word)
      continue;
    word &= match(w);
    while (word) {
      const auto i = w * 64 + std::countr_zero(word);
      word &= word - 1;
      if (i >= size)
        break;
      if (!bucket.active.test(i) || !bucket.boxes[i].intersects(box))
        continue;
      if (auto *entity = bucket.entities[i];
          entity && !visit(*entity, bucket.boxes[i]))
        return false;
    }
  }
  return true;
}

template <class E, class Traits, class Visit>
bool visitFlags(const EntitySectionStorageOf<E, Traits> &storage,
                const Aabb &box, std::uint8_t mask, Visit visit) {
  const auto wants = [mask](EntitySectionFlag f) {
    return (mask & static_cast<std::uint8_t>(f)) != 0;
  };
  const bool all =
      mask == 0 || mask == static_cast<std::uint8_t>(EntitySectionFlag::Active);
  const bool push = wants(EntitySectionFlag::Pushable);
  const bool hard = wants(EntitySectionFlag::HardCollider);
  const bool cart = wants(EntitySectionFlag::Minecart);
  const bool item = wants(EntitySectionFlag::Item);
  bool completed = true;
  storage.forEachAccessibleNonEmptySection(box, [&](const auto &bucket) {
    if (bucket.active.empty())
      return true;
    if (!all && !(push && !bucket.pushable.empty()) &&
        !(hard && !bucket.hardCollider.empty()) &&
        !(cart && !bucket.minecart.empty()) && !(item && !bucket.item.empty()))
      return true;
    const auto match = [&](std::size_t w) -> std::uint64_t {
      if (all)
        return ~std::uint64_t{0};
      return (push ? bucket.pushable.wordAt(w) : 0) |
             (hard ? bucket.hardCollider.wordAt(w) : 0) |
             (cart ? bucket.minecart.wordAt(w) : 0) |
             (item ? bucket.item.wordAt(w) : 0);
    };
    completed = visitWords(bucket, box, match, visit);
    return completed;
  });
  return completed;
}

} // namespace query_detail

// A zero mask selects all active entities. Other flags are alternatives.
// Return false from the visitor to stop the entire traversal.
template <class E, class Traits, class Visit>
bool visitEntitiesInFlags(const EntitySectionStorageOf<E, Traits> &storage,
                          const Aabb &box, std::uint8_t mask, Visit &&visit) {
  return query_detail::visitFlags(storage, box, mask,
                                  [&](E &e, const Aabb &) { return visit(e); });
}

template <class E, class Traits, class Visit>
bool visitEntitiesOfTypes(const EntitySectionStorageOf<E, Traits> &storage,
                          const Aabb &box, std::span<const std::uint16_t> ids,
                          Visit &&visit) {
  if (!storage.hasAnyOfTypes(ids))
    return true;
  using Bucket = typename EntitySectionStorageOf<E, Traits>::Bucket;
  decltype(Bucket::typeMask) wanted{};
  for (auto id : ids) {
    if (id < Bucket::kMaxIndexedTypeId)
      wanted[id / 64] |= std::uint64_t{1} << (id % 64);
  }
  auto emit = [&](E &e, const Aabb &) { return visit(e); };
  bool completed = true;
  storage.forEachAccessibleNonEmptySection(box, [&](const Bucket &bucket) {
    if (bucket.active.empty())
      return true;
    auto matched = wanted;
    std::uint64_t any = 0;
    for (std::size_t k = 0; k < matched.size(); ++k) {
      matched[k] &= bucket.typeMask[k];
      any |= matched[k];
    }
    if (!any)
      return true;
    // Union before visiting to preserve section order across types. Reacquire
    // planes per word because inserting a type can relocate the sorted table.
    const auto match = [&](std::size_t w) {
      std::uint64_t hits = 0;
      for (std::size_t k = 0; k < matched.size(); ++k) {
        for (auto bits = matched[k]; bits; bits &= bits - 1) {
          const auto id =
              static_cast<std::uint16_t>(k * 64 + std::countr_zero(bits));
          if (const auto *plane = bucket.findTypePlane(id))
            hits |= plane->wordAt(w);
        }
      }
      return hits;
    };
    completed = query_detail::visitWords(bucket, box, match, emit);
    return completed;
  });
  return completed;
}

namespace query_detail {

template <class E, class Traits, class Visit>
bool visitColliders(const EntitySectionStorageOf<E, Traits> &storage,
                    const Aabb &box, bool includePushable, Visit visit) {
  if (box.getXsize() < kCollisionEps || box.getYsize() < kCollisionEps ||
      box.getZsize() < kCollisionEps)
    return true;
  if (!storage.totalHardColliders() &&
      !(includePushable && storage.totalPushables()))
    return true;
  auto mask = static_cast<std::uint8_t>(EntitySectionFlag::HardCollider);
  if (includePushable)
    mask |= static_cast<std::uint8_t>(EntitySectionFlag::Pushable);
  return visitFlags(storage, box.inflate(kCollisionEps), mask, visit);
}

} // namespace query_detail

// Sweeps need touching faces. Occupancy tests require actual overlap.
template <class E, class Traits, class Accept>
void collectEntityCollisions(const EntitySectionStorageOf<E, Traits> &storage,
                             const Aabb &box, bool includePushable,
                             Accept &&accept, std::vector<ShapeBox> &out) {
  query_detail::visitColliders(
      storage, box, includePushable, [&](E &e, Aabb b) {
        if (accept(e))
          out.push_back({b.minX, b.minY, b.minZ, b.maxX, b.maxY, b.maxZ});
        return true;
      });
}

template <class E, class Traits, class Accept>
bool hasEntityCollision(const EntitySectionStorageOf<E, Traits> &storage,
                        const Aabb &box, bool includePushable,
                        Accept &&accept) {
  return !query_detail::visitColliders(
      storage, box, includePushable, [&](E &e, const Aabb &b) {
        return !(box.maxX > b.minX + kCollisionEps &&
                 box.minX < b.maxX - kCollisionEps &&
                 box.maxY > b.minY + kCollisionEps &&
                 box.minY < b.maxY - kCollisionEps &&
                 box.maxZ > b.minZ + kCollisionEps &&
                 box.minZ < b.maxZ - kCollisionEps && accept(e));
      });
}

} // namespace tuff::sim
