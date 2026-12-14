#pragma once
// 独立双缓冲写时复制（CoW）有序活跃实体刻列表（零 World/Entity/Block 依赖）：
// 对应原版 `net.minecraft.world.level.entity.EntityTickList`，保持插入顺序，
// 支持 O(1) 增删；迭代期间若发生增删，至多在首次变更时将活跃缓冲按链表顺序
// 紧凑拷贝到备用缓冲并切换，无增删的刻零拷贝。

#include "parallel_hashmap/phmap.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tuff {

template <class E> class EntityTickListOf {
public:
  EntityTickListOf() = default;
  EntityTickListOf(const EntityTickListOf &) = delete;
  EntityTickListOf &operator=(const EntityTickListOf &) = delete;
  EntityTickListOf(EntityTickListOf &&) = delete;
  EntityTickListOf &operator=(EntityTickListOf &&) = delete;

  void add(int entityId, E *entity) {
    if (!entity)
      return;
    ensureActiveIsNotIterated();
    active_->put(entityId, entity);
  }

  void add(E *entity)
    requires(requires(const E &e) {
      { e.id } -> std::convertible_to<int>;
    })
  {
    if (!entity)
      return;
    add(static_cast<int>(entity->id), entity);
  }

  void remove(int entityId) {
    if (!active_->idToSlot.contains(entityId))
      return;
    ensureActiveIsNotIterated();
    active_->erase(entityId);
  }

  bool contains(int entityId) const noexcept {
    return active_->idToSlot.contains(entityId);
  }

  std::size_t size() const noexcept { return active_->idToSlot.size(); }

  bool empty() const noexcept { return active_->idToSlot.empty(); }

  bool isIterating() const noexcept { return iterated_ != nullptr; }

  void clear() noexcept {
    if (iterated_ == nullptr) {
      buffers_[0].clear();
      buffers_[1].clear();
      active_ = &buffers_[0];
      passive_ = &buffers_[1];
      return;
    }
    if (iterated_ == active_) {
      passive_->clear();
      std::swap(active_, passive_);
    } else {
      active_->clear();
    }
  }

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
      E *entity = slot.entity;
      if (entity != nullptr)
        fn(*entity);
      idx = next;
    }
  }

private:
  static constexpr std::int32_t kNone = -1;

  struct Slot {
    int id = 0;
    E *entity = nullptr;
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

    void copyFrom(const Buffer &src) {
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
        slots.push_back(Slot{s.id, s.entity, prev, next});
        idToSlot.emplace(s.id, static_cast<std::uint32_t>(newIdx));
        ++newIdx;
        idx = s.next;
      }
      head = 0;
      tail = newIdx - 1;
    }

    void put(int entityId, E *entity) {
      auto it = idToSlot.find(entityId);
      if (it != idToSlot.end()) {
        slots[it->second].entity = entity;
        return;
      }
      const bool reused = (freeHead != kNone);
      std::int32_t idx = kNone;
      if (reused) {
        idx = freeHead;
      } else {
        if (slots.size() >=
            static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max())) {
          throw std::length_error("EntityTickListOf slot capacity exceeded");
        }
        idx = static_cast<std::int32_t>(slots.size());
        slots.push_back(Slot{entityId, entity, tail, kNone});
      }
      try {
        idToSlot.emplace(entityId, static_cast<std::uint32_t>(idx));
      } catch (...) {
        if (!reused)
          slots.pop_back();
        throw;
      }
      if (reused) {
        freeHead = slots[static_cast<std::size_t>(idx)].next;
        slots[static_cast<std::size_t>(idx)] =
            Slot{entityId, entity, tail, kNone};
      }
      if (tail != kNone)
        slots[static_cast<std::size_t>(tail)].next = idx;
      else
        head = idx;
      tail = idx;
    }

    void erase(int entityId) {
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
      slot.id = 0;
      slot.entity = nullptr;
      slot.prev = kNone;
      slot.next = freeHead;
      freeHead = idx;
    }
  };

  void ensureActiveIsNotIterated() {
    if (iterated_ == active_) {
      try {
        passive_->copyFrom(*active_);
      } catch (...) {
        passive_->clear();
        throw;
      }
      std::swap(active_, passive_);
    }
  }

  Buffer buffers_[2];
  Buffer *active_ = &buffers_[0];
  Buffer *passive_ = &buffers_[1];
  Buffer *iterated_ = nullptr;
};

} // namespace tuff
