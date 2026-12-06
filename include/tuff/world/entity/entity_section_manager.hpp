#pragma once
// 对齐原版 26.1 的实体区段存储、实体刻列表与实体生命周期管理器：
// - `EntitySectionBucket`：单区段 SoA 空间桶（平行实体/包围盒数组 + 64 位位平面）。
// - `EntityTickList`：双缓冲写时复制（CoW）活跃实体刻列表（对应 `EntityTickList.java`）。
// - `EntitySectionStorage`：O(1) 区段哈希表 + `sectionIds_` 有序集合 + 柱面 Y 位图快路径
//   （对应 `EntitySectionStorage.java`）。
// - `EntitySectionManager`：实体回调载体（`onEntityMove` / `onEntityRemove`）、UUID 集合、
//   按区块计数与待清扫标记（对应 `PersistentEntitySectionManager.java`）。
#include "tuff/world/level/engine_types.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace tuff {

class Entity;
class World;

// 对应原版 `SectionPos.blockToSectionCoord`：将世界坐标转换到 16 格区段坐标。
inline int blockToSection(double coordinate) noexcept {
  return static_cast<int>(std::floor(coordinate)) >> 4;
}

// 对应原版 `SectionPos.asLong(x, y, z)`：高 26 位存 x、中间 26 位存 z、低 12 位存 y。
inline std::uint64_t sectionPosKey(int x, int y, int z) noexcept {
  return ((static_cast<std::uint64_t>(x) & 0x3FFFFFFull) << 38) |
         ((static_cast<std::uint64_t>(z) & 0x3FFFFFFull) << 12) |
         (static_cast<std::uint64_t>(y) & 0xFFFull);
}

inline int sectionKeyX(std::uint64_t key) noexcept {
  return (static_cast<int>(key >> 38) & 0x3FFFFFF) << 6 >> 6;
}

inline int sectionKeyY(std::uint64_t key) noexcept {
  return (static_cast<int>(key) & 0xFFF) << 20 >> 20;
}

inline int sectionKeyZ(std::uint64_t key) noexcept {
  return (static_cast<int>(key >> 12) & 0x3FFFFFF) << 6 >> 6;
}

inline std::uint64_t entitySectionKey(const Vec3 &position) noexcept {
  return sectionPosKey(blockToSection(position.x), blockToSection(position.y),
                       blockToSection(position.z));
}

inline std::uint64_t entityColumnKey(int chunkX, int chunkZ) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX)) << 32) |
         static_cast<std::uint32_t>(chunkZ);
}

// 对应原版 `net.minecraft.world.level.entity.Visibility`：
// 区块在实体管理层面的可见性与刻活跃等级（HIDDEN / TRACKED / TICKING）。
enum class EntitySectionVisibility : std::uint8_t {
  Hidden = 0,
  Tracked = 1,
  Ticking = 2,
};

inline bool isEntitySectionAccessible(EntitySectionVisibility v) noexcept {
  return v != EntitySectionVisibility::Hidden;
}

// 实体区段位平面分类标记：用于在 `EntitySectionBucket` 中按类别在位运算层面快速筛选实体。
enum class EntitySectionFlag : std::uint8_t {
  Active = 1 << 0,
  Pushable = 1 << 1,
  HardCollider = 1 << 2,
  Minecart = 1 << 3,
  Item = 1 << 4,
};

// 按 16x16x16 区块区段组织实体的 SoA（Structure of Arrays）空间桶。
// 借助位平面按位与 + `std::countr_zero` 跳过不匹配槽位，并仅在连续的 `boxes` 数组相交时解引用 `Entity*`。
struct EntitySectionBucket {
  // 紧凑 64 位位图：区段内实体数 <= 64 时直接内联于 `inlineWord`，避免小桶堆分配；
  // 超过 64 个实体时再无缝迁移到 `overflowWords`。
  struct BitPlane {
    std::uint64_t inlineWord = 0;
    std::vector<std::uint64_t> overflowWords;
    std::uint32_t count = 0;

    bool empty() const noexcept { return count == 0; }
    std::uint64_t wordAt(std::size_t wordIdx) const noexcept {
      if (overflowWords.empty())
        return wordIdx == 0 ? inlineWord : 0ull;
      return wordIdx < overflowWords.size() ? overflowWords[wordIdx] : 0ull;
    }
    bool test(std::size_t idx) const noexcept {
      return ((wordAt(idx >> 6u) >> (idx & 63u)) & 1ull) != 0ull;
    }
    bool set(std::size_t idx, bool value) noexcept {
      const std::size_t wordIdx = idx >> 6u;
      const std::uint64_t mask = 1ull << (idx & 63u);
      std::uint64_t &word =
          overflowWords.empty() ? inlineWord : overflowWords[wordIdx];
      const bool prev = (word & mask) != 0ull;
      if (prev == value)
        return false;
      if (value) {
        word |= mask;
        ++count;
      } else {
        word &= ~mask;
        --count;
      }
      return true;
    }
    void orWord(std::size_t wordIdx, std::uint64_t bits) noexcept {
      if (bits == 0ull)
        return;
      std::uint64_t &word =
          overflowWords.empty() ? inlineWord : overflowWords[wordIdx];
      const std::uint64_t added = bits & ~word;
      if (added != 0ull) {
        word |= added;
        count += static_cast<std::uint32_t>(std::popcount(added));
      }
    }
    void pushBack(bool value, std::size_t oldSize);
    // 稀疏按需置位/清位（用于 `TypePlane`）：
    // `value == true` 且超出当前字长时按需扩容；`value == false` 时不分配、越界返回 false。
    bool setSparse(std::size_t idx, bool value) {
      const std::size_t wordIdx = idx >> 6u;
      const std::uint64_t mask = 1ull << (idx & 63u);
      if (!value) {
        if (overflowWords.empty()) {
          if (wordIdx != 0u || (inlineWord & mask) == 0ull)
            return false;
          inlineWord &= ~mask;
          --count;
          return true;
        }
        if (wordIdx >= overflowWords.size() ||
            (overflowWords[wordIdx] & mask) == 0ull)
          return false;
        overflowWords[wordIdx] &= ~mask;
        --count;
        return true;
      }
      if (overflowWords.empty()) {
        if (wordIdx == 0u) {
          if ((inlineWord & mask) != 0ull)
            return false;
          inlineWord |= mask;
          ++count;
          return true;
        }
        overflowWords.assign(wordIdx + 1u, 0ull);
        overflowWords[0] = inlineWord;
        inlineWord = 0ull;
      } else if (wordIdx >= overflowWords.size()) {
        overflowWords.resize(wordIdx + 1u, 0ull);
      }
      if ((overflowWords[wordIdx] & mask) != 0ull)
        return false;
      overflowWords[wordIdx] |= mask;
      ++count;
      return true;
    }
    static BitPlane makeWithSingleBit(std::size_t idx) {
      BitPlane bp;
      if (idx < 64u) {
        bp.inlineWord = 1ull << idx;
      } else {
        bp.overflowWords.assign((idx >> 6u) + 1u, 0ull);
        bp.overflowWords[idx >> 6u] = 1ull << (idx & 63u);
      }
      bp.count = 1u;
      return bp;
    }
    void trimTo(std::size_t newSize) noexcept {
      if (overflowWords.empty())
        return;
      if (newSize <= 64u) {
        inlineWord = overflowWords[0];
        overflowWords.clear();
      } else {
        const std::size_t newWords = (newSize + 63u) >> 6u;
        if (newWords < overflowWords.size())
          overflowWords.resize(newWords);
      }
    }
    void clear() noexcept {
      inlineWord = 0;
      overflowWords.clear();
      count = 0;
    }
    void clearAllBits() noexcept {
      inlineWord = 0;
      std::fill(overflowWords.begin(), overflowWords.end(), 0ull);
      count = 0;
    }
  };

  struct PosXZ {
    double x = 0.0;
    double z = 0.0;
  };
  static constexpr std::uint16_t kUnknownTypeId = 0xFFFFu;
  static constexpr std::size_t kMaxIndexedTypeId = 192u;

  struct TypePlane {
    std::uint16_t typeId = kUnknownTypeId;
    BitPlane bits;
  };

  EntitySectionBucket() = default;
  ~EntitySectionBucket();
  EntitySectionBucket(const EntitySectionBucket &) = delete;
  EntitySectionBucket &operator=(const EntitySectionBucket &) = delete;
  EntitySectionBucket(EntitySectionBucket &&) = delete;
  EntitySectionBucket &operator=(EntitySectionBucket &&) = delete;

  // 槽位总数（含待压缩的墓碑空洞），用于 `wordCount()` 与下标边界校验。
  std::size_t size() const noexcept { return entities.size(); }
  // 活跃非墓碑实体数。
  std::size_t liveCount() const noexcept { return active.count; }
  bool empty() const noexcept { return active.empty(); }
  bool isAccessible() const noexcept {
    return isEntitySectionAccessible(visibility);
  }
  bool isTicking() const noexcept {
    return visibility == EntitySectionVisibility::Ticking;
  }
  std::size_t wordCount() const noexcept {
    return (entities.size() + 63u) >> 6u;
  }
  bool setFlag(std::size_t idx, EntitySectionFlag flag, bool value) noexcept {
    switch (flag) {
    case EntitySectionFlag::Active:
      return active.set(idx, value);
    case EntitySectionFlag::Pushable:
      return pushable.set(idx, value);
    case EntitySectionFlag::HardCollider:
      return hardCollider.set(idx, value);
    case EntitySectionFlag::Minecart:
      return minecart.set(idx, value);
    case EntitySectionFlag::Item:
      return item.set(idx, value);
    }
    return false;
  }
  void append(Entity &entity, const Aabb &box, double posX, double posZ,
              bool isActive, bool isPushable, bool isHardCollider,
              bool isMinecart, bool isItem, bool isSimplePushTarget,
              std::uint16_t typeId = kUnknownTypeId);
  // O(1) 墓碑移除 + 尾空洞回收 + 阈值触发的保序压缩（100% 保持区段内插入序）。
  void eraseAt(std::size_t idx);
  void compact();
  // 清理 `typePlanes` 中的空墓碑条目并保持 `typeId` 升序；返回是否实际清除了墓碑或收缩了容量。
  bool compactTypePlanes();
  // 收缩高水位遗留的多余向量容量；返回是否发生收缩。
  bool shrinkExcessCapacity();
  void setTypeActive(std::size_t idx, bool value);
  void clear() noexcept;

  std::size_t liveTypePlaneCount() const noexcept {
    return static_cast<std::size_t>(std::popcount(typeMask[0]) +
                                    std::popcount(typeMask[1]) +
                                    std::popcount(typeMask[2]));
  }
  bool hasDeadTypePlanes() const noexcept {
    return typePlanes.size() > liveTypePlaneCount();
  }
  bool hasType(std::uint16_t typeId) const noexcept {
    if (typeId >= kMaxIndexedTypeId)
      return false;
    return ((typeMask[typeId >> 6u] >> (typeId & 63u)) & 1ull) != 0ull;
  }
  const BitPlane *findTypePlane(std::uint16_t typeId) const noexcept {
    if (!hasType(typeId))
      return nullptr;
    auto it = std::lower_bound(
        typePlanes.begin(), typePlanes.end(), typeId,
        [](const TypePlane &tp, std::uint16_t key) { return tp.typeId < key; });
    if (it != typePlanes.end() && it->typeId == typeId && !it->bits.empty())
      return &it->bits;
    return nullptr;
  }

  std::vector<Entity *> entities;
  std::vector<Aabb> boxes;
  std::vector<PosXZ> posXZ;
  std::vector<std::uint16_t> typeIds;
  std::array<std::uint64_t, 3> typeMask{};
  std::vector<TypePlane> typePlanes;
  BitPlane active;
  BitPlane pushable;
  BitPlane hardCollider;
  BitPlane minecart;
  BitPlane item;
  BitPlane simplePushTarget;
  EntitySectionVisibility visibility = EntitySectionVisibility::Ticking;
};

// 对应原版 `net.minecraft.world.level.entity.EntityTickList`：
// 双缓冲写时复制（CoW）有序活跃实体列表。保持插入顺序，支持 O(1) 增删；
// 迭代期间若发生增删，至多在首次变更时将活跃缓冲按链表顺序紧凑拷贝到备用缓冲并切换，
// 无增删的刻零拷贝。
class EntityTickList {
public:
  EntityTickList() = default;
  EntityTickList(const EntityTickList &) = delete;
  EntityTickList &operator=(const EntityTickList &) = delete;
  EntityTickList(EntityTickList &&) = delete;
  EntityTickList &operator=(EntityTickList &&) = delete;

  void add(Entity *entity);
  void remove(int entityId);
  bool contains(int entityId) const noexcept {
    return active_->idToSlot.contains(entityId);
  }
  std::size_t size() const noexcept { return active_->idToSlot.size(); }
  bool empty() const noexcept { return active_->idToSlot.empty(); }
  void clear() noexcept;

  template <class Fn> void forEach(Fn &&fn) {
    if (iterated_ != nullptr) {
      throw std::logic_error(
          "Only one concurrent EntityTickList iteration supported");
    }
    iterated_ = active_;
    struct Guard {
      Buffer **ptr;
      ~Guard() { *ptr = nullptr; }
    } guard{&iterated_};
    const Buffer *buf = iterated_;
    for (std::int32_t idx = buf->head; idx != kNone;) {
      const Slot &slot = buf->slots[static_cast<std::size_t>(idx)];
      const std::int32_t next = slot.next;
      Entity *entity = slot.entity;
      if (entity != nullptr)
        fn(*entity);
      idx = next;
    }
  }

private:
  static constexpr std::int32_t kNone = -1;
  struct Slot {
    Entity *entity = nullptr;
    std::int32_t prev = kNone;
    std::int32_t next = kNone;
  };
  struct Buffer {
    std::vector<Slot> slots;
    phmap::flat_hash_map<int, std::uint32_t> idToSlot;
    std::int32_t head = kNone;
    std::int32_t tail = kNone;
    std::int32_t freeHead = kNone;

    void clear() noexcept {
      slots.clear();
      idToSlot.clear();
      head = kNone;
      tail = kNone;
      freeHead = kNone;
    }
    void copyFrom(const Buffer &src);
    void put(int entityId, Entity *entity);
    void erase(int entityId);
  };

  void ensureActiveIsNotIterated();

  Buffer buffers_[2];
  Buffer *active_ = &buffers_[0];
  Buffer *passive_ = &buffers_[1];
  Buffer *iterated_ = nullptr;
};

// 对应原版 `net.minecraft.world.level.entity.EntitySectionStorage`：
// 使用扁平哈希表按 `SectionPos.asLong` O(1) 存取区段，同时维护与原版 `LongAVLTreeSet`
// 同序的 `sectionIds_` 及覆盖 `sy ∈ [-32, 31]` 的每柱面 64 位非空 Y 位图，
// 使常见范围查询完全绕开红黑树遍历且保持与原版完全一致的区段访问顺序。
class EntitySectionStorage {
public:
  static constexpr int kMinMaskSectionY = -32;
  static constexpr int kMaxMaskSectionY = 31;
  static constexpr std::int64_t kFastPathMaxColumns = 32;

  EntitySectionStorage() = default;
  ~EntitySectionStorage();
  EntitySectionStorage(const EntitySectionStorage &) = delete;
  EntitySectionStorage &operator=(const EntitySectionStorage &) = delete;
  EntitySectionStorage(EntitySectionStorage &&) = delete;
  EntitySectionStorage &operator=(EntitySectionStorage &&) = delete;

  bool empty() const noexcept { return sections_.empty(); }
  std::size_t sectionCount() const noexcept { return sections_.size(); }
  std::size_t totalHardColliders() const noexcept {
    return totalHardColliders_;
  }
  std::size_t totalPushables() const noexcept { return totalPushables_; }
  std::uint32_t totalOfType(std::uint16_t typeId) const noexcept {
    return typeId < EntitySectionBucket::kMaxIndexedTypeId
               ? totalByType_[typeId]
               : 0u;
  }
  bool hasAnyOfTypes(std::span<const std::uint16_t> typeIds) const noexcept {
    for (std::uint16_t tid : typeIds) {
      if (tid < EntitySectionBucket::kMaxIndexedTypeId && totalByType_[tid] > 0u)
        return true;
    }
    return false;
  }

  const EntitySectionBucket *getSection(std::uint64_t key) const noexcept {
    auto it = sections_.find(key);
    return it == sections_.end() ? nullptr : it->second.get();
  }

  EntitySectionBucket &getOrCreateSection(std::uint64_t key);
  void addEntity(Entity &entity, std::uint64_t sectionKey);
  void removeFromBucket(Entity &entity, std::uint64_t sectionKey,
                        EntitySectionBucket *bucket);
  void removeSection(std::uint64_t sectionKey);
  void setFlag(EntitySectionBucket &bucket, std::size_t idx,
               EntitySectionFlag flag, bool value) noexcept;
  void setChunkVisibility(int chunkX, int chunkZ,
                          EntitySectionVisibility visibility);
  bool clearChunkVisibility(int chunkX, int chunkZ);
  bool hasExplicitChunkVisibility(int chunkX, int chunkZ) const noexcept;
  EntitySectionVisibility chunkVisibility(int chunkX,
                                          int chunkZ) const noexcept;
  bool isChunkTicking(int chunkX, int chunkZ) const noexcept;
  // 周期性维护入口：压缩含槽位墓碑或类型墓碑的区段并按需收缩高水位容量。
  bool compactPeriodic();
  void detachAllEntities(class EntitySectionManager *owner) noexcept;

  // 对应原版 `EntitySectionStorage.forEachAccessibleNonEmptySection`：
  // 水平搜索范围外扩 2 格、向下外扩 4 格（`CHONKY_ENTITY_SEARCH_GRACE = 2`）。
  template <class F>
  void forEachAccessibleNonEmptySection(const Aabb &box, F &&visit) const {
    forEachAccessibleNonEmptySectionImpl(*this, box, std::forward<F>(visit));
  }

  template <class F>
  void forEachAccessibleNonEmptySectionMut(const Aabb &box, F &&visit) {
    forEachAccessibleNonEmptySectionImpl(*this, box, std::forward<F>(visit));
  }

  // `sectionIds_` 有序集合通用回退路径（同时暴露给测试用于校验快路径序一致性）。
  template <class F>
  void forEachAccessibleNonEmptySectionSlow(const Aabb &box, F &&visit) const {
    forEachAccessibleNonEmptySectionSlowImpl(*this, box, std::forward<F>(visit));
  }

  template <class F>
  void forEachAccessibleNonEmptySectionSlowMut(const Aabb &box, F &&visit) {
    forEachAccessibleNonEmptySectionSlowImpl(*this, box, std::forward<F>(visit));
  }

  // 遍历区块范围 `[minX, maxX] x [minZ, maxZ]` 全高度内所有非空区段。
  template <class F>
  void forEachSectionInChunkRange(int minX, int maxX, int minZ, int maxZ,
                                  F &&visit) const {
    if (sections_.empty() || maxX < minX || maxZ < minZ)
      return;
    const std::int64_t dx = static_cast<std::int64_t>(maxX) - minX + 1;
    const std::int64_t dz = static_cast<std::int64_t>(maxZ) - minZ + 1;
    if (outOfRangeYCount_ == 0u && dx <= 64 && dz <= 64 && (dx * dz) <= 64) {
      for (int x = minX; x <= maxX; ++x) {
        for (int z = minZ; z <= maxZ; ++z) {
          const auto colIt = columnYMask_.find(entityColumnKey(x, z));
          if (colIt == columnYMask_.end())
            continue;
          std::uint64_t bits = std::rotr(colIt->second, 32);
          while (bits != 0ull) {
            const unsigned r = static_cast<unsigned>(std::countr_zero(bits));
            bits &= (bits - 1ull);
            const int y = (r < 32u) ? static_cast<int>(r)
                                    : static_cast<int>(r) - 64;
            const auto secIt = sections_.find(sectionPosKey(x, y, z));
            if (secIt != sections_.end() && secIt->second &&
                !secIt->second->empty()) {
              visit(*secIt->second);
            }
          }
        }
      }
      return;
    }
    for (int x = minX; x <= maxX; ++x) {
      const std::uint64_t lowest = sectionPosKey(x, 0, 0);
      const std::uint64_t highest = sectionPosKey(x, -1, -1);
      for (auto it = sectionIds_.lower_bound(lowest);
           it != sectionIds_.end() && *it <= highest; ++it) {
        const std::uint64_t key = *it;
        const int z = sectionKeyZ(key);
        if (z < minZ || z > maxZ)
          continue;
        const auto secIt = sections_.find(key);
        if (secIt != sections_.end() && secIt->second &&
            !secIt->second->empty()) {
          visit(*secIt->second);
        }
      }
    }
  }

private:
  template <class Self, class F>
  static void forEachAccessibleNonEmptySectionImpl(Self &self, const Aabb &box,
                                                  F &&visit) {
    if (self.sections_.empty())
      return;
    const int xMin = blockToSection(box.minX - 2.0);
    const int yMin = blockToSection(box.minY - 4.0);
    const int zMin = blockToSection(box.minZ - 2.0);
    const int xMax = blockToSection(box.maxX + 2.0);
    const int yMax = blockToSection(box.maxY);
    const int zMax = blockToSection(box.maxZ + 2.0);
    if (xMax < xMin || yMax < yMin || zMax < zMin)
      return;
    const std::int64_t dx = static_cast<std::int64_t>(xMax) - xMin + 1;
    const std::int64_t dz = static_cast<std::int64_t>(zMax) - zMin + 1;
    if (self.outOfRangeYCount_ == 0u && yMin >= kMinMaskSectionY &&
        yMax <= kMaxMaskSectionY && dx <= kFastPathMaxColumns &&
        dz <= kFastPathMaxColumns && (dx * dz) <= kFastPathMaxColumns) {
      const unsigned lo = static_cast<unsigned>(yMin - kMinMaskSectionY);
      const unsigned hi = static_cast<unsigned>(yMax - kMinMaskSectionY);
      const unsigned span = hi - lo + 1u;
      const std::uint64_t rangeMask =
          (span == 64u ? ~std::uint64_t{0}
                       : ((std::uint64_t{1} << span) - 1ull))
          << lo;
      using BucketRef = std::conditional_t<std::is_const_v<Self>,
                                           const EntitySectionBucket &,
                                           EntitySectionBucket &>;
      auto visitColumn = [&](int x, int z) -> bool {
        const auto colIt = self.columnYMask_.find(entityColumnKey(x, z));
        if (colIt == self.columnYMask_.end())
          return true;
        // `columnYMask_` 位 `y + 32` 覆盖 `y ∈ [-32, 31]`；右循环移位 32 位后，
        // 低 32 位对应 `y = 0..31`，高 32 位对应 `y = -32..-1`，与 `SectionPos.asLong`
        // 低 12 位无符号升序完全一致。
        std::uint64_t bits = std::rotr(colIt->second & rangeMask, 32);
        while (bits != 0ull) {
          const unsigned r = static_cast<unsigned>(std::countr_zero(bits));
          bits &= (bits - 1ull);
          const int y = (r < 32u) ? static_cast<int>(r)
                                  : static_cast<int>(r) - 64;
          const auto secIt = self.sections_.find(sectionPosKey(x, y, z));
          if (secIt == self.sections_.end() || !secIt->second ||
              secIt->second->empty() || !secIt->second->isAccessible())
            continue;
          if constexpr (std::is_same_v<std::invoke_result_t<F &, BucketRef>,
                                       bool>) {
            if (!visit(*secIt->second))
              return false;
          } else {
            visit(*secIt->second);
          }
        }
        return true;
      };
      for (int x = xMin; x <= xMax; ++x) {
        if (zMax >= 0) {
          const int zStart = std::max(0, zMin);
          for (int z = zStart; z <= zMax; ++z) {
            if (!visitColumn(x, z))
              return;
          }
        }
        if (zMin < 0) {
          const int zEnd = std::min(-1, zMax);
          for (int z = zMin; z <= zEnd; ++z) {
            if (!visitColumn(x, z))
              return;
          }
        }
      }
      return;
    }
    forEachAccessibleNonEmptySectionSlowImpl(self, box,
                                             std::forward<F>(visit));
  }

  template <class Self, class F>
  static void forEachAccessibleNonEmptySectionSlowImpl(Self &self,
                                                      const Aabb &box,
                                                      F &&visit) {
    if (self.sections_.empty())
      return;
    const int xMin = blockToSection(box.minX - 2.0);
    const int yMin = blockToSection(box.minY - 4.0);
    const int zMin = blockToSection(box.minZ - 2.0);
    const int xMax = blockToSection(box.maxX + 2.0);
    const int yMax = blockToSection(box.maxY);
    const int zMax = blockToSection(box.maxZ + 2.0);
    using BucketRef = std::conditional_t<std::is_const_v<Self>,
                                         const EntitySectionBucket &,
                                         EntitySectionBucket &>;
    for (int x = xMin; x <= xMax; ++x) {
      const std::uint64_t lowest = sectionPosKey(x, 0, 0);
      // 不能使用右开区间上界键，否则当 x == -1 时高位会溢出回绕。
      const std::uint64_t highest = sectionPosKey(x, -1, -1);
      for (auto it = self.sectionIds_.lower_bound(lowest);
           it != self.sectionIds_.end() && *it <= highest; ++it) {
        const std::uint64_t key = *it;
        const int y = sectionKeyY(key);
        const int z = sectionKeyZ(key);
        if (y < yMin || y > yMax || z < zMin || z > zMax)
          continue;
        const auto secIt = self.sections_.find(key);
        if (secIt == self.sections_.end() || !secIt->second ||
            secIt->second->empty() || !secIt->second->isAccessible())
          continue;
        if constexpr (std::is_same_v<std::invoke_result_t<F &, BucketRef>,
                                     bool>) {
          if (!visit(*secIt->second))
            return;
        } else {
          visit(*secIt->second);
        }
      }
    }
  }

  phmap::flat_hash_map<std::uint64_t, std::unique_ptr<EntitySectionBucket>,
                       ChunkKeyHash>
      sections_;
  std::set<std::uint64_t> sectionIds_;
  phmap::flat_hash_map<std::uint64_t, std::uint64_t, ChunkKeyHash>
      columnYMask_;
  std::size_t outOfRangeYCount_ = 0;
  std::size_t totalHardColliders_ = 0;
  std::size_t totalPushables_ = 0;
  std::array<std::uint32_t, EntitySectionBucket::kMaxIndexedTypeId>
      totalByType_{};
  phmap::flat_hash_map<std::uint64_t, EntitySectionVisibility, ChunkKeyHash>
      chunkVisibility_;
};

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

  bool hasUuid(const std::array<std::int32_t, 4> &uuid) const noexcept {
    return knownUuids_.contains(uuid);
  }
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

  bool consumePendingSweep() noexcept {
    const bool pending = pendingEntitySweep_;
    pendingEntitySweep_ = false;
    return pending;
  }

private:
  void decrementChunkEntityCount(std::uint64_t chunkKey) noexcept;
  void syncChunkEntitiesTicking(int chunkX, int chunkZ, bool shouldTick);

  World *world_ = nullptr;
  EntitySectionStorage storage_;
  EntityTickList tickList_;
  phmap::flat_hash_set<std::array<std::int32_t, 4>, EntityUuidHash> knownUuids_;
  phmap::flat_hash_map<std::uint64_t, std::size_t, ChunkKeyHash>
      entityCountsByChunk_;
  bool pendingEntitySweep_ = false;
};

} // namespace tuff
