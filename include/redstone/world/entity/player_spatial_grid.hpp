#pragma once
/// @file player_spatial_grid.hpp
/// @brief 64x64 格（4x4 区块）二维 XZ 玩家空间索引网格，用于 O(1) 玩家增删改与零分配空间查询。

#include "redstone/world/level/engine_types.hpp"

#include "parallel_hashmap/phmap.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace redstone {

class Entity;

/// 2D XZ 玩家空间哈希网格（每格 64x64 方块 = 4x4 区块）。
/// - 维护连续紧凑数组 `entries_`（O(1) swap-remove）以及格桶 `cells_` 与实体下标映射 `indexByEntity_`；
/// - 查询期优先读取紧凑 `Entry` 上的坐标与 `spectator` 标志，跳过无关 `Entity*` 解引用；
/// - 无界最近玩家查询在玩家较多（> 32）时使用切比雪夫环扩张搜索，并在访问格数超过 `entries_.size()`
///   时自动退化为紧凑数组扫描，保证结果与全量扫描 100% 等价且绝不退化为空格扫屏。
class PlayerSpatialGrid {
public:
  static constexpr int kCellShift = 6;
  static constexpr int kCellSize = 1 << kCellShift;

  struct Entry {
    Entity *entity = nullptr;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    int cellX = 0;
    int cellZ = 0;
    bool spectator = false;
  };

  static int cellCoord(double v) noexcept {
    return static_cast<int>(std::floor(v)) >> kCellShift;
  }

  static std::uint64_t packCellKey(int cx, int cz) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
           static_cast<std::uint32_t>(cz);
  }

  PlayerSpatialGrid() = default;
  PlayerSpatialGrid(const PlayerSpatialGrid &) = delete;
  PlayerSpatialGrid &operator=(const PlayerSpatialGrid &) = delete;
  PlayerSpatialGrid(PlayerSpatialGrid &&other) noexcept
      : entries_(std::move(other.entries_)),
        indexByEntity_(std::move(other.indexByEntity_)),
        cells_(std::move(other.cells_)),
        nonSpectatorCount_(other.nonSpectatorCount_) {
    other.entries_.clear();
    other.indexByEntity_.clear();
    other.cells_.clear();
    other.nonSpectatorCount_ = 0;
  }
  PlayerSpatialGrid &operator=(PlayerSpatialGrid &&other) noexcept {
    if (this != &other) {
      entries_ = std::move(other.entries_);
      indexByEntity_ = std::move(other.indexByEntity_);
      cells_ = std::move(other.cells_);
      nonSpectatorCount_ = other.nonSpectatorCount_;
      other.entries_.clear();
      other.indexByEntity_.clear();
      other.cells_.clear();
      other.nonSpectatorCount_ = 0;
    }
    return *this;
  }

  void add(Entity &player);
  void remove(Entity &player);
  void updatePosition(Entity &player);
  void updateSpectator(Entity &player);
  void refreshAll();
  void clear() noexcept;

  bool empty() const noexcept { return entries_.empty(); }
  std::size_t size() const noexcept { return entries_.size(); }
  std::size_t nonSpectatorCount() const noexcept { return nonSpectatorCount_; }
  bool hasNonSpectatorPlayers() const noexcept {
    return nonSpectatorCount_ > 0;
  }
  std::size_t cellCount() const noexcept { return cells_.size(); }
  const std::vector<Entry> &entries() const noexcept { return entries_; }

  template <class Fn> void forEachPlayer(Fn &&fn) const {
    for (const Entry &entry : entries_) {
      if (!entry.entity || isEntityRemoved(entry.entity))
        continue;
      if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>, bool>) {
        if (!fn(*entry.entity))
          return;
      } else {
        fn(*entry.entity);
      }
    }
  }

  template <class Fn> void forEachNonSpectatorPlayer(Fn &&fn) const {
    if (nonSpectatorCount_ == 0)
      return;
    for (const Entry &entry : entries_) {
      if (entry.spectator || !entry.entity || isEntityRemoved(entry.entity))
        continue;
      if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>, bool>) {
        if (!fn(*entry.entity))
          return;
      } else {
        fn(*entry.entity);
      }
    }
  }

  /// 遍历 3D 球面 `distSq <= radius * radius` 内的全部非旁观者玩家（含边界，
  /// 对齐 `TargetingConditions` 与 `LookAtPlayerGoal`）。`radius < 0.0` 时遍历全部非旁观者玩家。
  template <class Fn>
  void forEachNonSpectatorPlayerInRadius(Vec3 center, double radius,
                                         Fn &&fn) const {
    if (nonSpectatorCount_ == 0)
      return;
    if (radius < 0.0) {
      forEachNonSpectatorPlayer(std::forward<Fn>(fn));
      return;
    }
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
              if (dx * dx + dy * dy + dz * dz <= radiusSq) {
                if (!entry.entity || isEntityRemoved(entry.entity))
                  continue;
                if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>,
                                             bool>) {
                  if (!fn(*entry.entity))
                    return;
                } else {
                  fn(*entry.entity);
                }
              }
            }
          }
        }
        return;
      }
    }
    for (const Entry &entry : entries_) {
      if (entry.spectator)
        continue;
      const double dx = entry.x - center.x;
      const double dy = entry.y - center.y;
      const double dz = entry.z - center.z;
      if (dx * dx + dy * dy + dz * dz <= radiusSq) {
        if (!entry.entity || isEntityRemoved(entry.entity))
          continue;
        if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>, bool>) {
          if (!fn(*entry.entity))
            return;
        } else {
          fn(*entry.entity);
        }
      }
    }
  }

  /// 遍历 2D XZ 矩形 `[minX, maxX] x [minZ, maxZ]` 内的全部非旁观者玩家。
  template <class Fn>
  void forEachNonSpectatorPlayerInBoxXZ(double minX, double maxX, double minZ,
                                        double maxZ, Fn &&fn) const {
    if (nonSpectatorCount_ == 0 || minX > maxX || minZ > maxZ)
      return;
    const double spanXEst = (maxX - minX) / static_cast<double>(kCellSize) + 2.0;
    const double spanZEst = (maxZ - minZ) / static_cast<double>(kCellSize) + 2.0;
    if (spanXEst * spanZEst <= static_cast<double>(entries_.size()) &&
        std::isfinite(minX) && std::isfinite(maxX) && std::isfinite(minZ) &&
        std::isfinite(maxZ) && std::abs(minX) < 1.0e8 &&
        std::abs(maxX) < 1.0e8 && std::abs(minZ) < 1.0e8 &&
        std::abs(maxZ) < 1.0e8) {
      const int minCx = cellCoord(minX);
      const int maxCx = cellCoord(maxX);
      const int minCz = cellCoord(minZ);
      const int maxCz = cellCoord(maxZ);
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
              if (entry.x >= minX && entry.x <= maxX && entry.z >= minZ &&
                  entry.z <= maxZ) {
                if (!entry.entity || isEntityRemoved(entry.entity))
                  continue;
                if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>,
                                             bool>) {
                  if (!fn(*entry.entity))
                    return;
                } else {
                  fn(*entry.entity);
                }
              }
            }
          }
        }
        return;
      }
    }
    for (const Entry &entry : entries_) {
      if (entry.spectator)
        continue;
      if (entry.x >= minX && entry.x <= maxX && entry.z >= minZ &&
          entry.z <= maxZ) {
        if (!entry.entity || isEntityRemoved(entry.entity))
          continue;
        if constexpr (std::is_same_v<std::invoke_result_t<Fn &, Entity &>, bool>) {
          if (!fn(*entry.entity))
            return;
        } else {
          fn(*entry.entity);
        }
      }
    }
  }

  /// 严格 3D 距离检查 `distSq < radius * radius`（对应火焰蔓延等严格开区间语义）。
  bool anyNonSpectatorPlayerWithin(Vec3 center, double radius) const;

  /// 严格 26.1 最近非旁观者玩家查询（`distSq < maxDistance * maxDistance`，`maxDistance < 0.0` 不设上限）。
  Entity *nearestNonSpectatorPlayer(Vec3 pos, double maxDistance) const;

private:
  static bool isEntityRemoved(const Entity *entity) noexcept;
  void removeFromCell(int cx, int cz, std::size_t idx);
  void replaceIndexInCell(int cx, int cz, std::size_t oldIdx,
                          std::size_t newIdx);
  void removeAtIndex(std::size_t erasedIdx);

  std::vector<Entry> entries_;
  phmap::flat_hash_map<Entity *, std::size_t> indexByEntity_;
  phmap::flat_hash_map<std::uint64_t, std::vector<std::size_t>, ChunkKeyHash>
      cells_;
  std::size_t nonSpectatorCount_ = 0;
};

} // namespace redstone
