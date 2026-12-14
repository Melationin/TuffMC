#pragma once
// 独立高性能 SoA 实体空间索引（零 World/Entity/Block/EntitySectionManager 依赖）：
// - `EntitySectionBucketOf<E, Traits>`：单区段 SoA 空间桶（平行实体/包围盒数组 + 64 位内联/溢出位平面）。
// - `EntitySectionStorageOf<E, Traits>`：O(1) 区段哈希表 + `sectionIds_` 有序集合 + 柱面 Y 位图快路径
//   （对应原版 `net.minecraft.world.level.entity.EntitySectionStorage`）。

#include "tuff/core/geometry.hpp"
#include "tuff/core/hash.hpp"
#include "parallel_hashmap/phmap.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace tuff {

// 非模板自检/版本辅助符号（定义于 `entity_spatial_index.cpp`）。
int entitySpatialIndexVersion() noexcept;

// 对应原版 `SectionPos.blockToSectionCoord`：将世界坐标转换到 16 格区段坐标。
inline int blockToSection(double coordinate) noexcept {
  return static_cast<int>(std::floor(coordinate)) >> 4;
}

// 对应原版 `SectionPos.asLong(x, y, z)`：高 26 位存 x、中间 26 位存 z、低 12 位存 y。
constexpr std::uint64_t sectionPosKey(int x, int y, int z) noexcept {
  return ((static_cast<std::uint64_t>(x) & 0x3FFFFFFull) << 38) |
         ((static_cast<std::uint64_t>(z) & 0x3FFFFFFull) << 12) |
         (static_cast<std::uint64_t>(y) & 0xFFFull);
}

constexpr int sectionKeyX(std::uint64_t key) noexcept {
  return static_cast<int>(
             static_cast<std::int32_t>(static_cast<std::uint32_t>(key >> 38)
                                       << 6)) >>
         6;
}

constexpr int sectionKeyY(std::uint64_t key) noexcept {
  return static_cast<int>(
             static_cast<std::int32_t>(static_cast<std::uint32_t>(key & 0xFFFull)
                                       << 20)) >>
         20;
}

constexpr int sectionKeyZ(std::uint64_t key) noexcept {
  return static_cast<int>(
             static_cast<std::int32_t>(static_cast<std::uint32_t>(key >> 12)
                                       << 6)) >>
         6;
}

inline std::uint64_t entitySectionKey(const Vec3 &position) noexcept {
  return sectionPosKey(blockToSection(position.x), blockToSection(position.y),
                       blockToSection(position.z));
}

constexpr std::uint64_t entityColumnKey(int chunkX, int chunkZ) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunkX))
          << 32) |
         static_cast<std::uint32_t>(chunkZ);
}

// 对应原版 `net.minecraft.world.level.entity.Visibility`：
// 区块在实体管理层面的可见性与刻活跃等级（HIDDEN / TRACKED / TICKING）。
enum class EntitySectionVisibility : std::uint8_t {
  Hidden = 0,
  Tracked = 1,
  Ticking = 2,
};

constexpr bool isEntitySectionAccessible(EntitySectionVisibility v) noexcept {
  return v != EntitySectionVisibility::Hidden;
}

// 实体区段位平面分类标记：用于在 `EntitySectionBucketOf` 中按类别在位运算层面快速筛选实体。
enum class EntitySectionFlag : std::uint8_t {
  Active = 1 << 0,
  Pushable = 1 << 1,
  HardCollider = 1 << 2,
  Minecart = 1 << 3,
  Item = 1 << 4,
};

// 从具体实体类型捕获的空间索引初始快照（供 `Traits::captureState` 返回）。
struct EntitySpatialState {
  Aabb bounds{};
  double posX = 0.0;
  double posZ = 0.0;
  bool isActive = true;
  bool isPushable = false;
  bool isHardCollider = false;
  bool isMinecart = false;
  bool isItem = false;
  bool isSimplePushTarget = false;
  std::uint16_t typeId = 0xFFFFu;
};

// 按 16x16x16 区块区段组织实体的 SoA（Structure of Arrays）空间桶。
// 借助位平面按位与 + `std::countr_zero` 跳过不匹配槽位，并仅在连续的 `boxes` 数组相交时解引用 `E*`。
template <class E, class Traits> struct EntitySectionBucketOf {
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
    inline void pushBack(bool value, std::size_t oldSize) {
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

  EntitySectionBucketOf() = default;
  ~EntitySectionBucketOf() {
    for (E *entity : entities) {
      if (entity)
        Traits::clearSlotIfMatches(*entity, this);
    }
  }
  EntitySectionBucketOf(const EntitySectionBucketOf &) = delete;
  EntitySectionBucketOf &operator=(const EntitySectionBucketOf &) = delete;
  EntitySectionBucketOf(EntitySectionBucketOf &&) = delete;
  EntitySectionBucketOf &operator=(EntitySectionBucketOf &&) = delete;

  // 槽位总数（含待压缩的墓碑空洞），用于 `wordCount()` 与下标边界校验。
  std::size_t size() const noexcept { return entities.size(); }
  // 活跃非墓碑实体数。
  std::size_t liveCount() const noexcept { return active.count; }
  // 当前仍绑定在该桶内的全部非空实体数（含活跃与暂时非活跃实体）。
  std::size_t occupiedCount() const noexcept { return occupiedCount_; }
  bool hasNoEntries() const noexcept { return occupiedCount_ == 0u; }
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

  void append(E &entity, const Aabb &box, double posX, double posZ,
              bool isActive, bool isPushable, bool isHardCollider,
              bool isMinecart, bool isItem, bool isSimplePushTarget,
              std::uint16_t typeId = kUnknownTypeId) {
    const std::size_t oldSize = entities.size();
    entities.push_back(&entity);
    boxes.push_back(box);
    posXZ.push_back(PosXZ{posX, posZ});
    typeIds.push_back(typeId);
    ++occupiedCount_;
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
        typePlanes.insert(
            it, TypePlane{typeId, BitPlane::makeWithSingleBit(oldSize)});
      }
      typeMask[typeId >> 6u] |= (1ull << (typeId & 63u));
    }
  }

  // O(1) 墓碑移除 + 尾空洞回收 + 阈值触发的保序压缩（100% 保持区段内插入序）。
  // 当 `allowCompact == false`（空间索引正在遍历该桶期间）仅做墓碑标记与解绑，
  // 不改变 `entities`/`boxes` 长度，待遍历结束后由 `trimTailAndCompactIfNeeded()` 统一收口。
  void eraseAt(std::size_t idx, bool allowCompact = true) {
    const std::size_t oldSize = entities.size();
    if (idx >= oldSize)
      return;
    if (E *removed = entities[idx]) {
      Traits::clearSlotIfMatches(*removed, this);
      if (occupiedCount_ > 0u)
        --occupiedCount_;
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

    if (!allowCompact)
      return;
    if (occupiedCount_ == 0u) {
      clear();
      return;
    }
    if (idx + 1u == oldSize) {
      trimTailNulls();
    }
    const std::size_t curSize = entities.size();
    if (curSize >= 64u && occupiedCount_ * 2u <= curSize) {
      compact();
    }
  }

  void trimTailNulls() {
    if (entities.empty() || entities.back() != nullptr)
      return;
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

  void trimTailAndCompactIfNeeded() {
    if (occupiedCount_ == 0u) {
      clear();
      return;
    }
    trimTailNulls();
    const std::size_t curSize = entities.size();
    if (curSize >= 64u && occupiedCount_ * 2u <= curSize) {
      compact();
    }
  }

  void compact() {
    const std::size_t oldSize = entities.size();
    const std::size_t occupied = occupiedCount_;
    if (occupied == 0u) {
      clear();
      return;
    }
    if (occupied == oldSize)
      return;

    const bool useOverflow = (occupied > 64u);
    const std::size_t newWords = (occupied + 63u) >> 6u;
    auto initPlane = [&](BitPlane &dst) {
      dst.inlineWord = 0ull;
      dst.overflowWords.clear();
      if (useOverflow)
        dst.overflowWords.assign(newWords, 0ull);
      dst.count = 0u;
    };

    BitPlane newActive;
    BitPlane newPushable;
    BitPlane newHardCollider;
    BitPlane newMinecart;
    BitPlane newItem;
    BitPlane newSimplePushTarget;
    initPlane(newActive);
    initPlane(newPushable);
    initPlane(newHardCollider);
    initPlane(newMinecart);
    initPlane(newItem);
    initPlane(newSimplePushTarget);

    const bool anyActive = !active.empty();
    const bool anyPushable = !pushable.empty();
    const bool anyHardCollider = !hardCollider.empty();
    const bool anyMinecart = !minecart.empty();
    const bool anyItem = !item.empty();
    const bool anySimplePushTarget = !simplePushTarget.empty();

    std::size_t writeIdx = 0;
    for (std::size_t readIdx = 0; readIdx < oldSize; ++readIdx) {
      E *e = entities[readIdx];
      if (!e)
        continue;
      if (writeIdx != readIdx) {
        entities[writeIdx] = e;
        boxes[writeIdx] = boxes[readIdx];
        posXZ[writeIdx] = posXZ[readIdx];
        typeIds[writeIdx] = typeIds[readIdx];
        Traits::updateSlotIndex(*e, static_cast<std::uint32_t>(writeIdx));
      }
      if (anyActive && active.test(readIdx))
        newActive.set(writeIdx, true);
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

    if (writeIdx == 0u) {
      occupiedCount_ = 0u;
      clear();
      return;
    }

    occupiedCount_ = writeIdx;
    entities.resize(writeIdx);
    boxes.resize(writeIdx);
    posXZ.resize(writeIdx);
    typeIds.resize(writeIdx);

    typeMask.fill(0ull);
    typePlanes.clear();
    std::uint16_t lastTid = kUnknownTypeId;
    std::size_t lastPlaneIdx = 0;
    for (std::size_t i = 0; i < writeIdx; ++i) {
      if (!newActive.test(i))
        continue;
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
        it = typePlanes.insert(
            it, TypePlane{tid, BitPlane::makeWithSingleBit(i)});
      } else {
        it->bits.setSparse(i, true);
      }
      lastTid = tid;
      lastPlaneIdx = static_cast<std::size_t>(it - typePlanes.begin());
    }

    if (useOverflow && writeIdx <= 64u) {
      newActive.trimTo(writeIdx);
      newPushable.trimTo(writeIdx);
      newHardCollider.trimTo(writeIdx);
      newMinecart.trimTo(writeIdx);
      newItem.trimTo(writeIdx);
      newSimplePushTarget.trimTo(writeIdx);
    }
    active = std::move(newActive);
    pushable = std::move(newPushable);
    hardCollider = std::move(newHardCollider);
    minecart = std::move(newMinecart);
    item = std::move(newItem);
    simplePushTarget = std::move(newSimplePushTarget);
  }

  // 清理 `typePlanes` 中的空墓碑条目并保持 `typeId` 升序；返回是否实际清除了墓碑或收缩了容量。
  bool compactTypePlanes() {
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

  // 收缩高水位遗留的多余向量容量；返回是否发生收缩。
  bool shrinkExcessCapacity() {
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

  void setTypeActive(std::size_t idx, bool value) {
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

  void clear() noexcept {
    for (E *entity : entities) {
      if (entity)
        Traits::clearSlotIfMatches(*entity, this);
    }
    entities.clear();
    boxes.clear();
    posXZ.clear();
    typeIds.clear();
    occupiedCount_ = 0u;
    typeMask.fill(0ull);
    typePlanes.clear();
    active.clear();
    pushable.clear();
    hardCollider.clear();
    minecart.clear();
    item.clear();
    simplePushTarget.clear();
  }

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

  std::vector<E *> entities;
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
  std::size_t occupiedCount_ = 0u;
};

// 对应原版 `net.minecraft.world.level.entity.EntitySectionStorage`：
// 使用扁平哈希表按 `SectionPos.asLong` O(1) 存取区段，同时维护与原版 `LongAVLTreeSet`
// 同序的 `sectionIds_` 及覆盖 `sy ∈ [-32, 31]` 的每柱面 64 位非空 Y 位图，
// 使常见范围查询完全绕开红黑树遍历且保持与原版完全一致的区段访问顺序。
template <class E, class Traits> class EntitySectionStorageOf {
public:
  using Bucket = EntitySectionBucketOf<E, Traits>;

  static constexpr int kMinMaskSectionY = -32;
  static constexpr int kMaxMaskSectionY = 31;
  static constexpr std::int64_t kFastPathMaxColumns = 32;

  EntitySectionStorageOf() = default;
  ~EntitySectionStorageOf() = default;
  EntitySectionStorageOf(const EntitySectionStorageOf &) = delete;
  EntitySectionStorageOf &operator=(const EntitySectionStorageOf &) = delete;
  EntitySectionStorageOf(EntitySectionStorageOf &&) = delete;
  EntitySectionStorageOf &operator=(EntitySectionStorageOf &&) = delete;

  bool empty() const noexcept { return sections_.empty(); }
  std::size_t sectionCount() const noexcept { return sections_.size(); }
  std::size_t totalHardColliders() const noexcept {
    return totalHardColliders_;
  }
  std::size_t totalPushables() const noexcept { return totalPushables_; }
  std::uint32_t totalOfType(std::uint16_t typeId) const noexcept {
    return typeId < Bucket::kMaxIndexedTypeId ? totalByType_[typeId] : 0u;
  }
  bool hasAnyOfTypes(std::span<const std::uint16_t> typeIds) const noexcept {
    for (std::uint16_t tid : typeIds) {
      if (tid < Bucket::kMaxIndexedTypeId && totalByType_[tid] > 0u)
        return true;
    }
    return false;
  }

  const Bucket *getSection(std::uint64_t key) const noexcept {
    auto it = sections_.find(key);
    return it == sections_.end() ? nullptr : it->second.get();
  }

  Bucket &getOrCreateSection(std::uint64_t key) {
    auto [it, inserted] = sections_.try_emplace(key);
    if (inserted || !it->second) {
      it->second = std::make_unique<Bucket>();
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

  void addEntity(E &entity, std::uint64_t sectionKey) {
    Bucket &bucket = getOrCreateSection(sectionKey);
    const std::size_t index = bucket.size();
    const EntitySpatialState state = Traits::captureState(entity);
    bucket.append(entity, state.bounds, state.posX, state.posZ, state.isActive,
                  state.isPushable, state.isHardCollider, state.isMinecart,
                  state.isItem, state.isSimplePushTarget, state.typeId);
    if (state.isActive && state.typeId < Bucket::kMaxIndexedTypeId)
      ++totalByType_[state.typeId];
    if (state.isPushable)
      ++totalPushables_;
    if (state.isHardCollider)
      ++totalHardColliders_;
    Traits::bindSlot(entity, sectionKey, &bucket,
                     static_cast<std::uint32_t>(index));
  }

  void removeFromBucket(E &entity, std::uint64_t sectionKey, Bucket *bucket) {
    if (!bucket) {
      Traits::clearSlot(entity);
      return;
    }
    std::size_t idx = Traits::slotIndex(entity);
    if (idx >= bucket->entities.size() || bucket->entities[idx] != &entity) {
      auto found =
          std::find(bucket->entities.begin(), bucket->entities.end(), &entity);
      if (found == bucket->entities.end()) {
        Traits::clearSlot(entity);
        return;
      }
      idx = static_cast<std::size_t>(found - bucket->entities.begin());
    }
    const bool wasActive = bucket->active.test(idx);
    const std::uint16_t wasTypeId =
        idx < bucket->typeIds.size() ? bucket->typeIds[idx]
                                     : Bucket::kUnknownTypeId;
    const bool wasPushable = bucket->pushable.test(idx);
    const bool wasHardCollider = bucket->hardCollider.test(idx);
    const bool iterating = iterationDepth_ > 0u;
    bucket->eraseAt(idx, /*allowCompact=*/!iterating);
    if (wasActive && wasTypeId < Bucket::kMaxIndexedTypeId &&
        totalByType_[wasTypeId] > 0u) {
      --totalByType_[wasTypeId];
    }
    if (wasPushable && totalPushables_ > 0u)
      --totalPushables_;
    if (wasHardCollider && totalHardColliders_ > 0u)
      --totalHardColliders_;
    if (iterating) {
      if (bucket->hasNoEntries() ||
          (!bucket->entities.empty() && bucket->entities.back() == nullptr) ||
          (bucket->size() >= 64u &&
           bucket->occupiedCount() * 2u <= bucket->size())) {
        deferredSectionCleanups_.push_back(sectionKey);
      }
    } else if (bucket->hasNoEntries()) {
      removeSection(sectionKey);
    }
  }

  void removeSection(std::uint64_t sectionKey) {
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

  void setFlag(Bucket &bucket, std::size_t idx, EntitySectionFlag flag,
               bool value) noexcept {
    if (!bucket.setFlag(idx, flag, value))
      return;
    if (flag == EntitySectionFlag::Active) {
      const std::uint16_t tid =
          idx < bucket.typeIds.size() ? bucket.typeIds[idx]
                                      : Bucket::kUnknownTypeId;
      bucket.setTypeActive(idx, value);
      if (tid < Bucket::kMaxIndexedTypeId) {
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

  void setChunkVisibility(int chunkX, int chunkZ,
                          EntitySectionVisibility visibility) {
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
        const int y =
            (r < 32u) ? static_cast<int>(r) : static_cast<int>(r) - 64;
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

  bool clearChunkVisibility(int chunkX, int chunkZ) {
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

  bool hasExplicitChunkVisibility(int chunkX, int chunkZ) const noexcept {
    return chunkVisibility_.contains(entityColumnKey(chunkX, chunkZ));
  }

  EntitySectionVisibility chunkVisibility(int chunkX,
                                          int chunkZ) const noexcept {
    const auto it = chunkVisibility_.find(entityColumnKey(chunkX, chunkZ));
    if (it != chunkVisibility_.end())
      return it->second;
    return EntitySectionVisibility::Ticking;
  }

  bool isChunkTicking(int chunkX, int chunkZ) const noexcept {
    const auto it = chunkVisibility_.find(entityColumnKey(chunkX, chunkZ));
    if (it != chunkVisibility_.end())
      return it->second == EntitySectionVisibility::Ticking;
    return true;
  }

  // 周期性维护入口：压缩含槽位墓碑或类型墓碑的区段并按需收缩高水位容量。
  bool compactPeriodic() {
    if (iterationDepth_ > 0u)
      return false;
    bool compactedAny = false;
    for (auto &[key, bucketPtr] : sections_) {
      (void)key;
      if (!bucketPtr)
        continue;
      Bucket &bucket = *bucketPtr;
      const std::size_t totalSlots = bucket.size();
      const std::size_t occupiedSlots = bucket.occupiedCount();
      const std::size_t deadSlots =
          totalSlots > occupiedSlots ? (totalSlots - occupiedSlots) : 0u;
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

  // 遍历全部区段中的所有非空实体槽位并调用 `fn(*entity)`。
  template <class Fn> void forEachTrackedEntity(Fn &&fn) noexcept {
    for (auto &[key, bucket] : sections_) {
      (void)key;
      if (!bucket)
        continue;
      for (E *entity : bucket->entities) {
        if (entity)
          fn(*entity);
      }
    }
  }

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
    IterationGuard guard(*this);
    const std::int64_t dx = static_cast<std::int64_t>(maxX) - minX + 1;
    const std::int64_t dz = static_cast<std::int64_t>(maxZ) - minZ + 1;
    if (outOfRangeYCount_ == 0u && dx <= 64 && dz <= 64 && (dx * dz) <= 64) {
      auto visitColumn = [&](int x, int z) {
        const auto colIt = columnYMask_.find(entityColumnKey(x, z));
        if (colIt == columnYMask_.end())
          return;
        std::uint64_t bits = std::rotr(colIt->second, 32);
        while (bits != 0ull) {
          const unsigned r = static_cast<unsigned>(std::countr_zero(bits));
          bits &= (bits - 1ull);
          const int y =
              (r < 32u) ? static_cast<int>(r) : static_cast<int>(r) - 64;
          const auto secIt = sections_.find(sectionPosKey(x, y, z));
          if (secIt != sections_.end() && secIt->second &&
              !secIt->second->empty()) {
            visit(*secIt->second);
          }
        }
      };
      // 与 `SectionPos.asLong` 的无符号 26 位 Z 序保持一致：先 z >= 0，再 z < 0。
      for (int x = minX; x <= maxX; ++x) {
        if (maxZ >= 0) {
          const int zStart = std::max(0, minZ);
          for (int z = zStart; z <= maxZ; ++z)
            visitColumn(x, z);
        }
        if (minZ < 0) {
          const int zEnd = std::min(-1, maxZ);
          for (int z = minZ; z <= zEnd; ++z)
            visitColumn(x, z);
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
  struct IterationGuard {
    const EntitySectionStorageOf &storage;
    explicit IterationGuard(const EntitySectionStorageOf &s) noexcept
        : storage(s) {
      ++storage.iterationDepth_;
    }
    ~IterationGuard() noexcept {
      if (--storage.iterationDepth_ == 0u &&
          !storage.deferredSectionCleanups_.empty()) {
        const_cast<EntitySectionStorageOf &>(storage).flushDeferredCleanups();
      }
    }
    IterationGuard(const IterationGuard &) = delete;
    IterationGuard &operator=(const IterationGuard &) = delete;
  };

  void flushDeferredCleanups() noexcept {
    std::vector<std::uint64_t> pending;
    pending.swap(deferredSectionCleanups_);
    for (std::uint64_t sectionKey : pending) {
      auto it = sections_.find(sectionKey);
      if (it == sections_.end() || !it->second)
        continue;
      if (it->second->hasNoEntries()) {
        removeSection(sectionKey);
      } else {
        try {
          it->second->trimTailAndCompactIfNeeded();
        } catch (...) {
        }
      }
    }
  }

  template <class Self, class F>
  static void forEachAccessibleNonEmptySectionImpl(Self &self, const Aabb &box,
                                                   F &&visit) {
    if (self.sections_.empty())
      return;
    IterationGuard guard(self);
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
      using BucketRef =
          std::conditional_t<std::is_const_v<Self>, const Bucket &, Bucket &>;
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
          const int y =
              (r < 32u) ? static_cast<int>(r) : static_cast<int>(r) - 64;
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
    forEachAccessibleNonEmptySectionSlowImpl(self, box, std::forward<F>(visit));
  }

  template <class Self, class F>
  static void forEachAccessibleNonEmptySectionSlowImpl(Self &self,
                                                       const Aabb &box,
                                                       F &&visit) {
    if (self.sections_.empty())
      return;
    IterationGuard guard(self);
    const int xMin = blockToSection(box.minX - 2.0);
    const int yMin = blockToSection(box.minY - 4.0);
    const int zMin = blockToSection(box.minZ - 2.0);
    const int xMax = blockToSection(box.maxX + 2.0);
    const int yMax = blockToSection(box.maxY);
    const int zMax = blockToSection(box.maxZ + 2.0);
    using BucketRef =
        std::conditional_t<std::is_const_v<Self>, const Bucket &, Bucket &>;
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

  phmap::flat_hash_map<std::uint64_t, std::unique_ptr<Bucket>, ChunkKeyHash>
      sections_;
  std::set<std::uint64_t> sectionIds_;
  phmap::flat_hash_map<std::uint64_t, std::uint64_t, ChunkKeyHash>
      columnYMask_;
  std::size_t outOfRangeYCount_ = 0;
  std::size_t totalHardColliders_ = 0;
  std::size_t totalPushables_ = 0;
  std::array<std::uint32_t, Bucket::kMaxIndexedTypeId> totalByType_{};
  phmap::flat_hash_map<std::uint64_t, EntitySectionVisibility, ChunkKeyHash>
      chunkVisibility_;
  mutable std::uint32_t iterationDepth_ = 0u;
  mutable std::vector<std::uint64_t> deferredSectionCleanups_;
};

} // namespace tuff
