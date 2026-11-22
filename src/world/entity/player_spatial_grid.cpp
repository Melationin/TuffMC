#include "redstone/world/entity/player_spatial_grid.hpp"

#include "redstone/world/entity/entity.hpp"

#include <algorithm>
#include <cmath>

namespace redstone {

bool PlayerSpatialGrid::isEntityRemoved(const Entity *entity) noexcept {
  return entity == nullptr || entity->isRemoved();
}

void PlayerSpatialGrid::removeFromCell(int cx, int cz, std::size_t idx) {
  const auto key = packCellKey(cx, cz);
  const auto it = cells_.find(key);
  if (it == cells_.end())
    return;
  auto &bucket = it->second;
  for (std::size_t i = 0; i < bucket.size(); ++i) {
    if (bucket[i] == idx) {
      bucket[i] = bucket.back();
      bucket.pop_back();
      break;
    }
  }
  if (bucket.empty())
    cells_.erase(it);
}

void PlayerSpatialGrid::replaceIndexInCell(int cx, int cz, std::size_t oldIdx,
                                           std::size_t newIdx) {
  const auto it = cells_.find(packCellKey(cx, cz));
  if (it == cells_.end())
    return;
  for (std::size_t &slot : it->second) {
    if (slot == oldIdx) {
      slot = newIdx;
      return;
    }
  }
}

void PlayerSpatialGrid::removeAtIndex(std::size_t erasedIdx) {
  const Entry removed = entries_[erasedIdx];
  indexByEntity_.erase(removed.entity);
  if (!removed.spectator && nonSpectatorCount_ > 0)
    --nonSpectatorCount_;
  removeFromCell(removed.cellX, removed.cellZ, erasedIdx);

  const std::size_t lastIdx = entries_.size() - 1;
  if (erasedIdx != lastIdx) {
    const Entry moved = entries_[lastIdx];
    entries_[erasedIdx] = moved;
    indexByEntity_[moved.entity] = erasedIdx;
    replaceIndexInCell(moved.cellX, moved.cellZ, lastIdx, erasedIdx);
  }
  entries_.pop_back();
}

void PlayerSpatialGrid::add(Entity &player) {
  if (player.isRemoved()) {
    remove(player);
    return;
  }
  const auto existing = indexByEntity_.find(&player);
  if (existing != indexByEntity_.end()) {
    Entry &entry = entries_[existing->second];
    entry.x = player.position.x;
    entry.y = player.position.y;
    entry.z = player.position.z;
    const int newCx = cellCoord(entry.x);
    const int newCz = cellCoord(entry.z);
    if (newCx != entry.cellX || newCz != entry.cellZ) {
      removeFromCell(entry.cellX, entry.cellZ, existing->second);
      entry.cellX = newCx;
      entry.cellZ = newCz;
      cells_[packCellKey(newCx, newCz)].push_back(existing->second);
    }
    const bool newSpec = player.isSpectator();
    if (newSpec != entry.spectator) {
      entry.spectator = newSpec;
      if (newSpec) {
        if (nonSpectatorCount_ > 0)
          --nonSpectatorCount_;
      } else {
        ++nonSpectatorCount_;
      }
    }
    return;
  }

  const std::size_t idx = entries_.size();
  const double px = player.position.x;
  const double py = player.position.y;
  const double pz = player.position.z;
  const int cx = cellCoord(px);
  const int cz = cellCoord(pz);
  const bool spec = player.isSpectator();
  entries_.push_back(Entry{&player, px, py, pz, cx, cz, spec});
  indexByEntity_.emplace(&player, idx);
  cells_[packCellKey(cx, cz)].push_back(idx);
  if (!spec)
    ++nonSpectatorCount_;
}

void PlayerSpatialGrid::remove(Entity &player) {
  const auto it = indexByEntity_.find(&player);
  if (it == indexByEntity_.end())
    return;
  removeAtIndex(it->second);
}

void PlayerSpatialGrid::updatePosition(Entity &player) {
  const auto it = indexByEntity_.find(&player);
  if (it == indexByEntity_.end())
    return;
  const std::size_t idx = it->second;
  Entry &entry = entries_[idx];
  entry.x = player.position.x;
  entry.y = player.position.y;
  entry.z = player.position.z;
  const int newCx = cellCoord(entry.x);
  const int newCz = cellCoord(entry.z);
  if (newCx != entry.cellX || newCz != entry.cellZ) {
    removeFromCell(entry.cellX, entry.cellZ, idx);
    entry.cellX = newCx;
    entry.cellZ = newCz;
    cells_[packCellKey(newCx, newCz)].push_back(idx);
  }
}

void PlayerSpatialGrid::updateSpectator(Entity &player) {
  const auto it = indexByEntity_.find(&player);
  if (it == indexByEntity_.end())
    return;
  Entry &entry = entries_[it->second];
  const bool spec = player.isSpectator();
  if (spec != entry.spectator) {
    entry.spectator = spec;
    if (spec) {
      if (nonSpectatorCount_ > 0)
        --nonSpectatorCount_;
    } else {
      ++nonSpectatorCount_;
    }
  }
}

void PlayerSpatialGrid::refreshAll() {
  if (entries_.empty())
    return;
  std::size_t i = 0;
  while (i < entries_.size()) {
    Entity *entity = entries_[i].entity;
    if (!entity || entity->isRemoved()) {
      removeAtIndex(i);
      continue;
    }
    Entry &entry = entries_[i];
    entry.x = entity->position.x;
    entry.y = entity->position.y;
    entry.z = entity->position.z;
    const int newCx = cellCoord(entry.x);
    const int newCz = cellCoord(entry.z);
    if (newCx != entry.cellX || newCz != entry.cellZ) {
      removeFromCell(entry.cellX, entry.cellZ, i);
      entry.cellX = newCx;
      entry.cellZ = newCz;
      cells_[packCellKey(newCx, newCz)].push_back(i);
    }
    const bool spec = entity->isSpectator();
    if (spec != entry.spectator) {
      entry.spectator = spec;
      if (spec) {
        if (nonSpectatorCount_ > 0)
          --nonSpectatorCount_;
      } else {
        ++nonSpectatorCount_;
      }
    }
    ++i;
  }
}

void PlayerSpatialGrid::clear() noexcept {
  entries_.clear();
  indexByEntity_.clear();
  cells_.clear();
  nonSpectatorCount_ = 0;
}

bool PlayerSpatialGrid::anyNonSpectatorPlayerWithin(Vec3 center,
                                                    double radius) const {
  if (nonSpectatorCount_ == 0)
    return false;
  if (radius < 0.0) {
    for (const Entry &entry : entries_) {
      if (!entry.spectator && entry.entity && !entry.entity->isRemoved())
        return true;
    }
    return false;
  }
  if (radius == 0.0)
    return false;
  const double radiusSq = radius * radius;
  const double approxSpan = (2.0 * radius) / static_cast<double>(kCellSize) + 2.0;
  if (approxSpan * approxSpan <= static_cast<double>(entries_.size()) &&
      std::isfinite(center.x) && std::isfinite(center.z) &&
      std::abs(center.x) + radius < 1.0e8 &&
      std::abs(center.z) + radius < 1.0e8) {
    const int minCx = cellCoord(center.x - radius);
    const int maxCx = cellCoord(center.x + radius);
    const int minCz = cellCoord(center.z - radius);
    const int maxCz = cellCoord(center.z + radius);
    const std::uint64_t spanX = static_cast<std::uint64_t>(
        static_cast<std::int64_t>(maxCx) - minCx + 1);
    const std::uint64_t spanZ = static_cast<std::uint64_t>(
        static_cast<std::int64_t>(maxCz) - minCz + 1);
    if (spanX <= entries_.size() && spanZ <= entries_.size() &&
        spanX * spanZ <= entries_.size()) {
      for (int cx = minCx; cx <= maxCx; ++cx) {
        for (int cz = minCz; cz <= maxCz; ++cz) {
          const auto it = cells_.find(packCellKey(cx, cz));
          if (it == cells_.end())
            continue;
          for (const std::size_t idx : it->second) {
            const Entry &entry = entries_[idx];
            if (entry.spectator)
              continue;
            const double dx = entry.x - center.x;
            const double dy = entry.y - center.y;
            const double dz = entry.z - center.z;
            if (dx * dx + dy * dy + dz * dz < radiusSq && entry.entity &&
                !entry.entity->isRemoved()) {
              return true;
            }
          }
        }
      }
      return false;
    }
  }
  for (const Entry &entry : entries_) {
    if (entry.spectator)
      continue;
    const double dx = entry.x - center.x;
    const double dy = entry.y - center.y;
    const double dz = entry.z - center.z;
    if (dx * dx + dy * dy + dz * dz < radiusSq && entry.entity &&
        !entry.entity->isRemoved()) {
      return true;
    }
  }
  return false;
}

Entity *PlayerSpatialGrid::nearestNonSpectatorPlayer(Vec3 pos,
                                                     double maxDistance) const {
  if (nonSpectatorCount_ == 0)
    return nullptr;
  if (maxDistance == 0.0)
    return nullptr;

  double bestDistSq = -1.0;
  std::size_t bestIdx = 0;
  Entity *result = nullptr;

  if (maxDistance > 0.0) {
    const double maxDistSq = maxDistance * maxDistance;
    const double approxSpan =
        (2.0 * maxDistance) / static_cast<double>(kCellSize) + 2.0;
    if (approxSpan * approxSpan <= static_cast<double>(entries_.size()) &&
        std::isfinite(pos.x) && std::isfinite(pos.z) &&
        std::abs(pos.x) + maxDistance < 1.0e8 &&
        std::abs(pos.z) + maxDistance < 1.0e8) {
      const int minCx = cellCoord(pos.x - maxDistance);
      const int maxCx = cellCoord(pos.x + maxDistance);
      const int minCz = cellCoord(pos.z - maxDistance);
      const int maxCz = cellCoord(pos.z + maxDistance);
      const std::uint64_t spanX = static_cast<std::uint64_t>(
          static_cast<std::int64_t>(maxCx) - minCx + 1);
      const std::uint64_t spanZ = static_cast<std::uint64_t>(
          static_cast<std::int64_t>(maxCz) - minCz + 1);
      if (spanX <= entries_.size() && spanZ <= entries_.size() &&
          spanX * spanZ <= entries_.size()) {
        for (int cx = minCx; cx <= maxCx; ++cx) {
          for (int cz = minCz; cz <= maxCz; ++cz) {
            const auto it = cells_.find(packCellKey(cx, cz));
            if (it == cells_.end())
              continue;
            for (const std::size_t idx : it->second) {
              const Entry &entry = entries_[idx];
              if (entry.spectator)
                continue;
              const double dx = entry.x - pos.x;
              const double dy = entry.y - pos.y;
              const double dz = entry.z - pos.z;
              const double distSq = dx * dx + dy * dy + dz * dz;
              if (distSq < maxDistSq &&
                  (bestDistSq < 0.0 || distSq < bestDistSq ||
                   (distSq == bestDistSq && idx < bestIdx)) &&
                  entry.entity && !entry.entity->isRemoved()) {
                bestDistSq = distSq;
                bestIdx = idx;
                result = entry.entity;
              }
            }
          }
        }
        return result;
      }
    }

    for (std::size_t i = 0; i < entries_.size(); ++i) {
      const Entry &entry = entries_[i];
      if (entry.spectator)
        continue;
      const double dx = entry.x - pos.x;
      const double dy = entry.y - pos.y;
      const double dz = entry.z - pos.z;
      const double distSq = dx * dx + dy * dy + dz * dz;
      if (distSq < maxDistSq &&
          (bestDistSq < 0.0 || distSq < bestDistSq ||
           (distSq == bestDistSq && i < bestIdx)) &&
          entry.entity && !entry.entity->isRemoved()) {
        bestDistSq = distSq;
        bestIdx = i;
        result = entry.entity;
      }
    }
    return result;
  }

  // maxDistance < 0.0 (unbounded)
  if (entries_.size() <= 32 || !std::isfinite(pos.x) ||
      !std::isfinite(pos.z) || std::abs(pos.x) >= 1.0e8 ||
      std::abs(pos.z) >= 1.0e8) {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      const Entry &entry = entries_[i];
      if (entry.spectator)
        continue;
      const double dx = entry.x - pos.x;
      const double dy = entry.y - pos.y;
      const double dz = entry.z - pos.z;
      const double distSq = dx * dx + dy * dy + dz * dz;
      if ((bestDistSq < 0.0 || distSq < bestDistSq ||
           (distSq == bestDistSq && i < bestIdx)) &&
          entry.entity && !entry.entity->isRemoved()) {
        bestDistSq = distSq;
        bestIdx = i;
        result = entry.entity;
      }
    }
    return result;
  }

  // Expanding Chebyshev ring search on the 64x64 grid.
  const int originCx = cellCoord(pos.x);
  const int originCz = cellCoord(pos.z);
  auto visitCell = [&](int cx, int cz) {
    const auto it = cells_.find(packCellKey(cx, cz));
    if (it == cells_.end())
      return;
    for (const std::size_t idx : it->second) {
      const Entry &entry = entries_[idx];
      if (entry.spectator)
        continue;
      const double dx = entry.x - pos.x;
      const double dy = entry.y - pos.y;
      const double dz = entry.z - pos.z;
      const double distSq = dx * dx + dy * dy + dz * dz;
      if ((bestDistSq < 0.0 || distSq < bestDistSq ||
           (distSq == bestDistSq && idx < bestIdx)) &&
          entry.entity && !entry.entity->isRemoved()) {
        bestDistSq = distSq;
        bestIdx = idx;
        result = entry.entity;
      }
    }
  };

  std::size_t cellsVisited = 0;
  for (int r = 0;; ++r) {
    if (result != nullptr && r > 0) {
      const double minRingDist =
          static_cast<double>(r - 1) * static_cast<double>(kCellSize);
      if (minRingDist * minRingDist > bestDistSq)
        break;
    }
    const std::size_t ringCells =
        (r == 0) ? 1u
                 : static_cast<std::size_t>(8) * static_cast<std::size_t>(r);
    if (cellsVisited + ringCells > entries_.size()) {
      // Fallback: finish via dense entries_ scan so isolated distant players
      // never cause excessive empty-ring scans.
      for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Entry &entry = entries_[i];
        if (entry.spectator)
          continue;
        const double dx = entry.x - pos.x;
        const double dy = entry.y - pos.y;
        const double dz = entry.z - pos.z;
        const double distSq = dx * dx + dy * dy + dz * dz;
        if ((bestDistSq < 0.0 || distSq < bestDistSq ||
             (distSq == bestDistSq && i < bestIdx)) &&
            entry.entity && !entry.entity->isRemoved()) {
          bestDistSq = distSq;
          bestIdx = i;
          result = entry.entity;
        }
      }
      break;
    }
    cellsVisited += ringCells;
    if (r == 0) {
      visitCell(originCx, originCz);
    } else {
      for (int cx = originCx - r; cx <= originCx + r; ++cx) {
        visitCell(cx, originCz - r);
        visitCell(cx, originCz + r);
      }
      for (int cz = originCz - r + 1; cz <= originCz + r - 1; ++cz) {
        visitCell(originCx - r, cz);
        visitCell(originCx + r, cz);
      }
    }
  }
  return result;
}

} // namespace redstone
