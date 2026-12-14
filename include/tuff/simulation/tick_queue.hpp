#pragma once
// 分区块计划刻多路归并调度队列（`TickQueueOf<Target>` / `ChunkTicksOf<Target>`，零 World 依赖）：
// 对应原版 `LevelTicks<T>` 与 `LevelChunkTicks<T>`，通过位置就绪谓词与派发回调解耦世界查询与执行。
#include "parallel_hashmap/phmap.h"
#include "tuff/core/hash.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/scheduled_tick.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace tuff {

// 对应 LevelTicks.sortContainersToTick 对单区块堆顶位置的三态就绪判定：
// - NotLoaded: 区块未加载，保持原有 nextTickForContainer 索引并跳过
// - Deferred: 区块已加载但暂不满足 ticking 票据门控，写回 head->trigger 后跳过
// - Ready: 就绪，移出 nextTickForContainer 并压入本刻待排空最小堆
enum class TickReadyStatus : std::uint8_t {
  Ready = 0,
  NotLoaded = 1,
  Deferred = 2,
};

template <class Target> struct TickKey {
  std::uint64_t packedPos = 0;
  const Target *target = nullptr;
};
static_assert(sizeof(TickKey<Block>) == 16);

template <class Target>
inline std::size_t tickKeyHash(const TickKey<Target> &key) noexcept {
  auto hash = key.packedPos * 0x9E3779B97F4A7C15ull;
  hash ^= static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(key.target)) *
          0x9E3779B185EBCA87ull;
  hash ^= hash >> 29;
  hash *= 0x9E3779B97F4A7C15ull;
  hash ^= hash >> 32;
  return static_cast<std::size_t>(hash);
}

template <class Target>
inline bool tickKeyEquals(const TickKey<Target> &a,
                          const TickKey<Target> &b) noexcept {
  return a.packedPos == b.packedPos && a.target == b.target;
}

// 值为堆中同键的条目数。0 表示只保留了尚未解包的存档键，首次恢复将其转为 1。
// 待执行集合也使用计数，避免逐次扫描整个队列来判断是否还有重复项。
template <class Target> class TickKeySet {
  struct Hasher {
    std::size_t operator()(const TickKey<Target> &key) const noexcept {
      return tickKeyHash(key);
    }
  };
  struct Eq {
    bool operator()(const TickKey<Target> &a,
                    const TickKey<Target> &b) const noexcept {
      return tickKeyEquals(a, b);
    }
  };
  using Set = phmap::flat_hash_map<TickKey<Target>, std::size_t, Hasher, Eq>;

public:
  std::size_t size() const { return set_.size(); }
  std::size_t capacity() const { return set_.bucket_count(); }
  bool contains(const TickKey<Target> &key) const {
    return set_.contains(key);
  }
  bool reserveKey(const TickKey<Target> &key) {
    return set_.emplace(key, 0u).second;
  }
  bool insert(const TickKey<Target> &key) {
    return set_.emplace(key, 1u).second;
  }
  void addOccurrence(const TickKey<Target> &key) { ++set_[key]; }
  void erase(const TickKey<Target> &key) {
    auto it = set_.find(key);
    if (it == set_.end())
      return;
    if (it->second > 1)
      --it->second;
    else
      set_.erase(it);
  }
  void clear() { set_.clear(); }
  void release() { Set{}.swap(set_); }
  void compactIfNeeded() {
    if (set_.empty()) {
      if (set_.bucket_count() > 0)
        release();
      return;
    }
    const std::size_t cap = set_.bucket_count();
    if (cap > 32 && set_.size() * 6 <= cap)
      set_.rehash(0);
  }

private:
  Set set_;
};

template <class V> class FlatChunkMap {
  using Map = phmap::flat_hash_map<std::uint64_t, V, ChunkKeyHash>;

public:
  std::size_t size() const { return map_.size(); }
  V *find(std::uint64_t key) {
    auto it = map_.find(key);
    return it == map_.end() ? nullptr : &it->second;
  }
  const V *find(std::uint64_t key) const {
    auto it = map_.find(key);
    return it == map_.end() ? nullptr : &it->second;
  }
  void set(std::uint64_t key, const V &value) {
    map_.insert_or_assign(key, value);
  }
  bool erase(std::uint64_t key) { return map_.erase(key) > 0; }
  template <class F> void forEach(F &&visitor) const {
    for (const auto &[k, v] : map_)
      visitor(k, v);
  }
  void clear() { map_.clear(); }

private:
  Map map_;
};

// ---------------------------------------------------------------------------
// 对应 LevelChunkTicks<ScheduledTick>：单区块按 DRAIN_ORDER 排序的最小堆，
// 以及按 ScheduledTick.UNIQUE_TICK_HASH 构成的（位置，目标对象身份）去重集合。
// Target 在方块队列中为 Block、在流体队列中为 Fluid，使被调度对象保持强类型指针而非类型擦除。
// 存在原因：每条 QueuedTick 连续存放于堆数组中并保留完整的 64 位子刻序号，从而支撑大规模红石电路的密集调度且在超过 INT32_MAX 后仍保持原版排序。
// ---------------------------------------------------------------------------
template <class Target> struct QueuedTick {
  std::uint64_t packedPos = 0;
  const Target *target = nullptr;
  std::int64_t trigger = 0;
  std::int64_t order = 0;
  std::int32_t priority = 0;

  static QueuedTick fromScheduled(const ScheduledTick &tick,
                                  const Target *t) noexcept {
    return QueuedTick{packTickPos(tick.pos), t, tick.trigger, tick.order,
                      static_cast<std::int32_t>(tick.priority)};
  }
  ScheduledTick toBlockScheduledTick() const {
    return ScheduledTick{unpackTickPos(packedPos),
                         target ? BlockRef(*target) : BlockRef{}, trigger,
                         priority, order};
  }
  ScheduledTick toFluidScheduledTick() const {
    return ScheduledTick{unpackTickPos(packedPos), BlockRef{}, trigger,
                         priority, order};
  }
};
static_assert(sizeof(QueuedTick<Block>) == 40);

template <class Target> struct QueuedDrainOrder {
  bool operator()(const QueuedTick<Target> &a,
                  const QueuedTick<Target> &b) const noexcept {
    if (a.trigger != b.trigger)
      return a.trigger > b.trigger;
    if (a.priority != b.priority)
      return a.priority > b.priority;
    return a.order > b.order;
  }
};

template <class Target> struct QueuedIntraOrder {
  bool operator()(const QueuedTick<Target> &a,
                  const QueuedTick<Target> &b) const noexcept {
    if (a.priority != b.priority)
      return a.priority > b.priority;
    return a.order > b.order;
  }
};

// 按触发刻、优先级与子刻顺序组织单个区块内的计划刻最小堆，并维护同位置同目标的去重集合。
template <class Target> struct ChunkTicksOf {
  std::vector<QueuedTick<Target>> heap; // 按 QueuedDrainOrder 排列的最小堆
  TickKeySet<Target> ticksPerPosition;
  std::uint64_t generation = 0;

  const QueuedTick<Target> *peek() const {
    return heap.empty() ? nullptr : &heap.front();
  }
  std::size_t count() const { return heap.size(); }
  bool has(Pos pos, const Target *target) const {
    return ticksPerPosition.contains(TickKey<Target>{packTickPos(pos), target});
  }
  void releaseStorage() {
    std::vector<QueuedTick<Target>>{}.swap(heap);
    ticksPerPosition.release();
  }
  // 在计划刻峰值回落或彻底排空后收缩底层缓冲区，避免单区块长期滞留历史峰值内存。
  void compact() {
    if (heap.empty()) {
      if (ticksPerPosition.size() == 0) {
        if (heap.capacity() > 0 || ticksPerPosition.capacity() > 0)
          releaseStorage();
        return;
      }
      if (heap.capacity() > 0)
        std::vector<QueuedTick<Target>>{}.swap(heap);
      ticksPerPosition.compactIfNeeded();
      return;
    }
    if (heap.capacity() > 32 && heap.size() * 4 <= heap.capacity()) {
      std::vector<QueuedTick<Target>> shrunk;
      shrunk.reserve(std::max<std::size_t>(16, heap.size() * 2));
      shrunk.assign(heap.begin(), heap.end());
      heap.swap(shrunk);
    }
    ticksPerPosition.compactIfNeeded();
  }
  QueuedTick<Target> push(const ScheduledTick &tick, const Target *target) {
    const auto entry = QueuedTick<Target>::fromScheduled(tick, target);
    heap.push_back(entry);
    std::push_heap(heap.begin(), heap.end(), QueuedDrainOrder<Target>{});
    return entry;
  }
  bool reserveKey(Pos pos, const Target *target) {
    return ticksPerPosition.reserveKey(TickKey<Target>{packTickPos(pos), target});
  }
  bool schedule(const ScheduledTick &tick, const Target *target,
                QueuedTick<Target> *addedOut = nullptr) {
    const TickKey<Target> key{packTickPos(tick.pos), target};
    if (!ticksPerPosition.insert(key))
      return false;
    try {
      const auto entry = push(tick, target);
      if (addedOut)
        *addedOut = entry;
    } catch (...) {
      ticksPerPosition.erase(key);
      throw;
    }
    return true;
  }
  QueuedTick<Target> scheduleUnchecked(const ScheduledTick &tick,
                                       const Target *target) {
    const auto entry = QueuedTick<Target>::fromScheduled(tick, target);
    heap.push_back(entry);
    try {
      ticksPerPosition.addOccurrence({entry.packedPos, target});
    } catch (...) {
      heap.pop_back();
      throw;
    }
    std::push_heap(heap.begin(), heap.end(), QueuedDrainOrder<Target>{});
    return entry;
  }
  QueuedTick<Target> poll() {
    if (heap.empty())
      throw std::out_of_range("poll on empty chunk tick heap");
    std::pop_heap(heap.begin(), heap.end(), QueuedDrainOrder<Target>{});
    QueuedTick<Target> entry = heap.back();
    heap.pop_back();
    ticksPerPosition.erase(TickKey<Target>{entry.packedPos, entry.target});
    if (heap.empty() && ticksPerPosition.size() == 0 &&
        (heap.capacity() > 64 || ticksPerPosition.capacity() > 64))
      releaseStorage();
    return entry;
  }
};

// ---------------------------------------------------------------------------
// 对应 LevelTicks<ScheduledTick>：管理各区块容器、nextTickForContainer 索引，以及
// LevelTicks.collectTicks / drainContainers / runCollectedTicks 的本刻排空状态。
// ServerLevel 为 Block 和 Fluid 各持有一个实例（blockTicks / fluidTicks），各自拥有独立的 65536 上限预算，
// 因此按被调度对象类型模板化，使两者复用完全一致的多路归并调度算法。
// ---------------------------------------------------------------------------
template <class Target> struct TickQueueOf {
  using ChunkTicks = ChunkTicksOf<Target>;
  struct Entry {
    std::uint64_t key = 0;
    ChunkTicks *container = nullptr;
  };
  struct EntryOrder {
    bool operator()(const Entry &a, const Entry &b) const {
      const QueuedTick<Target> *left = a.container->peek();
      const QueuedTick<Target> *right = b.container->peek();
      if (!left || !right)
        return left == nullptr && right != nullptr;
      return QueuedIntraOrder<Target>{}(*left, *right);
    }
  };
  // 每个容器在映射期间保持稳定的堆内存地址（由 deque<unique_ptr> 持有所有权）。
  // 移除容器时会先清理所有瞬态引用，随后立即擦除该独占所有权指针。
  std::deque<std::unique_ptr<ChunkTicks>> storage;
  FlatChunkMap<ChunkTicks *> containers;
  FlatChunkMap<std::int64_t> nextTickForContainer;
  std::vector<Entry> containersToTick; // 按 EntryOrder 排列的最小堆
  std::deque<QueuedTick<Target>> toRunThisTick;
  mutable TickKeySet<Target> toRunThisTickSet;
  mutable bool toRunSetBuilt = false;

private:
  struct Candidate {
    std::uint64_t key;
    std::uint64_t generation = 0;
    std::uint64_t packedPos = 0;
    std::int64_t trigger = 0;
  };
  std::vector<Candidate> dueScratch;
  std::uint64_t nextGeneration_ = 0;
  bool ticking_ = false;

  // Only one collection or dispatch may own the scratch buffers at a time.
  // Unstarted ticks stay in dispatch order and count against the next budget.
  struct TickGuard {
    TickQueueOf &queue;
    explicit TickGuard(TickQueueOf &q) : queue(q) {
      if (queue.ticking_)
        throw std::logic_error("nested tick or collectTicks");
      queue.ticking_ = true;
    }
    ~TickGuard() {
      queue.containersToTick.clear();
      queue.dueScratch.clear();
      queue.ticking_ = false;
    }
  };

public:

  // 对应 LevelTicks.addContainer：为每个进入可刻状态的区块注册一个空容器。
  void addContainer(std::uint64_t key) {
    if (containers.find(key))
      return;
    storage.emplace_back(std::make_unique<ChunkTicks>());
    storage.back()->generation = ++nextGeneration_;
    try {
      containers.set(key, storage.back().get());
    } catch (...) {
      storage.pop_back();
      throw;
    }
  }
  bool hasContainer(std::uint64_t key) const {
    return containers.find(key) != nullptr;
  }
  // 清理所有引用该区块容器的瞬态索引（nextTickForContainer、containersToTick、toRunThisTick）
  // 并立即擦除独占 unique_ptr，从而在区块卸载时立刻释放容器存储。
  void removeContainer(std::uint64_t key) {
    auto existing = containers.find(key);
    if (!existing)
      return;
    ChunkTicks *removing = *existing;
    nextTickForContainer.erase(key);
    containersToTick.erase(
        std::remove_if(containersToTick.begin(), containersToTick.end(),
                       [key](const Entry &entry) { return entry.key == key; }),
        containersToTick.end());
    std::make_heap(containersToTick.begin(), containersToTick.end(),
                   EntryOrder{});
    const std::size_t beforeRun = toRunThisTick.size();
    std::erase_if(toRunThisTick, [key](const QueuedTick<Target> &entry) {
      return chunkKeyForPos(unpackTickPos(entry.packedPos)) == key;
    });
    if (toRunThisTick.size() != beforeRun && toRunSetBuilt) {
      toRunSetBuilt = false;
      toRunThisTickSet.clear();
    }
    containers.erase(key);
    auto storageIt =
        std::find_if(storage.begin(), storage.end(),
                     [removing](const auto &candidate) {
                       return candidate.get() == removing;
                     });
    if (storageIt != storage.end())
      storage.erase(storageIt);
  }
  void updateContainerScheduling(std::uint64_t key, std::int64_t trigger) {
    nextTickForContainer.set(key, trigger);
  }
  // 对应 LevelChunkTicks.onTickAdded：仅当新加入的计划刻成为区块堆顶时，才需要更新该区块的下次触发索引。
  void onTickAdded(std::uint64_t key, ChunkTicks &container,
                   const QueuedTick<Target> &tick) {
    const QueuedTick<Target> *head = container.peek();
    if (head && head->packedPos == tick.packedPos &&
        head->target == tick.target && head->trigger == tick.trigger &&
        head->priority == tick.priority && head->order == tick.order)
      updateContainerScheduling(key, head->trigger);
  }
  bool reserveKey(std::uint64_t key, Pos pos, const Target *target) {
    auto *container = containers.find(key);
    if (!container)
      return false;
    return (*container)->reserveKey(pos, target);
  }
  bool has(std::uint64_t key, Pos pos, const Target *target) const {
    const auto *container = containers.find(key);
    return container && (*container)->has(pos, target);
  }
  // 对应 LevelTicks.schedule：目标位置所属区块没有容器时直接丢弃。
  bool schedule(std::uint64_t key, const ScheduledTick &tick,
                const Target *target) {
    auto *container = containers.find(key);
    if (!container)
      return false; // 对应原版 "Trying to schedule tick in not loaded position"
    QueuedTick<Target> entry{};
    if (!(*container)->schedule(tick, target, &entry))
      return false;
    onTickAdded(key, **container, entry);
    return true;
  }
  bool restore(std::uint64_t key, const ScheduledTick &tick,
               const Target *target) {
    auto *container = containers.find(key);
    if (!container)
      return false;
    const QueuedTick<Target> entry = (*container)->scheduleUnchecked(tick, target);
    onTickAdded(key, **container, entry);
    return true;
  }
  std::size_t count() const {
    std::size_t total = 0;
    containers.forEach([&](std::uint64_t, ChunkTicks *container) {
      total += container->count();
    });
    return total;
  }

private:
  bool canScheduleMoreTicks(int maxTicks) const {
    return static_cast<int>(toRunThisTick.size()) < maxTicks;
  }
  void pushContainer(const Entry &entry) {
    containersToTick.push_back(entry);
    std::push_heap(containersToTick.begin(), containersToTick.end(),
                   EntryOrder{});
  }
  Entry popContainer() {
    std::pop_heap(containersToTick.begin(), containersToTick.end(),
                  EntryOrder{});
    Entry entry = containersToTick.back();
    containersToTick.pop_back();
    return entry;
  }

public:
  // ready 回调支持 TickReadyStatus 或 bool（false 表示 Deferred）。
  // 回调可通过队列接口增删区块、调度或清理计划刻，但不可嵌套 tick/collectTicks。
  // run 回调对应 ServerLevel.tickBlock / tickFluid：执行前由调用方重新读取目标状态并校验身份。
  template <class Ready, class Run>
  void tick(std::int64_t gameTime, int maxTicks, Ready &&ready, Run &&run) {
    TickGuard guard(*this);
    collectImpl(gameTime, maxTicks, std::forward<Ready>(ready));
    while (maxTicks > 0 && !toRunThisTick.empty()) {
      --maxTicks;
      QueuedTick<Target> entry = std::move(toRunThisTick.front());
      toRunThisTick.pop_front();
      if (toRunSetBuilt)
        toRunThisTickSet.erase({entry.packedPos, entry.target});
      run(unpackTickPos(entry.packedPos), entry.target);
    }
    if (toRunThisTick.empty())
      cleanupAfterTick();
  }
  // 按需懒构建本刻待执行集合，避免绝大多数不调用 willTickThisTick 的游戏刻付出额外哈希构建开销。
  bool willTickThisTick(Pos pos, const Target *target) const {
    const auto packedPos = packTickPos(pos);
    if (!toRunSetBuilt && !toRunThisTick.empty()) {
      toRunThisTickSet.clear();
      for (const auto &entry : toRunThisTick)
        toRunThisTickSet.addOccurrence({entry.packedPos, entry.target});
      toRunSetBuilt = true;
    }
    return toRunSetBuilt &&
           toRunThisTickSet.contains(TickKey<Target>{packedPos, target});
  }
  template <class Ready>
  void collectTicks(std::int64_t gameTime, int maxTicks, Ready &&ready) {
    TickGuard guard(*this);
    collectImpl(gameTime, maxTicks, std::forward<Ready>(ready));
  }

private:
  template <class Ready>
  void collectImpl(std::int64_t gameTime, int maxTicks, Ready &&ready) {
    sortContainersToTick(gameTime, std::forward<Ready>(ready));
    // A previous collect or a ready callback may have built the lazy index.
    if (toRunSetBuilt && !containersToTick.empty()) {
      toRunSetBuilt = false;
      toRunThisTickSet.clear();
    }
    drainContainers(gameTime, maxTicks);
    rescheduleLeftoverContainers();
  }
  // 对应 LevelTicks.sortContainersToTick：仅筛选堆顶时间已到期的区块容器，避免扫描全图区块。
  template <class Ready>
  void sortContainersToTick(std::int64_t gameTime, Ready &&ready) {
    dueScratch.clear();
    nextTickForContainer.forEach([&](std::uint64_t key, std::int64_t next) {
      if (next <= gameTime)
        dueScratch.push_back(Candidate{key});
    });
    // ready may remove, replace, clear or grow any chunk. Keep only values
    // until ALL callbacks finish, then build the heap from fresh lookups.
    std::size_t readyCount = 0;
    for (auto candidate : dueScratch) {
      const auto key = candidate.key;
      {
        const auto *slot = containers.find(key);
        const auto *head = slot && *slot ? (*slot)->peek() : nullptr;
        if (!head) {
          nextTickForContainer.erase(key);
          continue;
        }
        if (head->trigger > gameTime) {
          updateContainerScheduling(key, head->trigger);
          continue;
        }
        candidate.generation = (*slot)->generation;
        candidate.packedPos = head->packedPos;
        candidate.trigger = head->trigger;
      }
      const Pos headPos = unpackTickPos(candidate.packedPos);
      TickReadyStatus status;
      if constexpr (std::is_same_v<std::invoke_result_t<Ready &, Pos>, bool>) {
        status = ready(headPos) ? TickReadyStatus::Ready
                                : TickReadyStatus::Deferred;
      } else {
        status = ready(headPos);
      }
      if (status == TickReadyStatus::NotLoaded)
        continue;
      if (status == TickReadyStatus::Deferred) {
        const auto *slot = containers.find(key);
        const auto *head = slot && *slot ? (*slot)->peek() : nullptr;
        if (head)
          updateContainerScheduling(key, head->trigger);
        else
          nextTickForContainer.erase(key);
        continue;
      }
      dueScratch[readyCount++] = candidate;
    }
    for (std::size_t i = 0; i < readyCount; ++i) {
      const auto &candidate = dueScratch[i];
      const auto key = candidate.key;
      const auto *slot = containers.find(key);
      const auto *head = slot && *slot ? (*slot)->peek() : nullptr;
      if (!head) {
        nextTickForContainer.erase(key);
        continue;
      }
      if ((*slot)->generation != candidate.generation ||
          head->packedPos != candidate.packedPos ||
          head->trigger != candidate.trigger || head->trigger > gameTime) {
        updateContainerScheduling(key, head->trigger);
        continue;
      }
      // Keep the index until drain commits. A throwing callback or allocation
      // then needs no allocating recovery path to make this chunk visible.
      pushContainer(Entry{key, *slot});
    }
  }
  void drainContainers(std::int64_t gameTime, int maxTicks) {
    while (canScheduleMoreTicks(maxTicks) && !containersToTick.empty()) {
      const Entry entry = popContainer();
      ChunkTicks &container = *entry.container;
      const auto *head = container.peek();
      if (!head) {
        nextTickForContainer.erase(entry.key);
        continue;
      }
      toRunThisTick.push_back(*head);
      container.poll();
      drainFromCurrentContainer(container, gameTime, maxTicks);
      const QueuedTick<Target> *next = container.peek();
      if (next) {
        if (next->trigger <= gameTime && canScheduleMoreTicks(maxTicks))
          pushContainer(entry);
        else
          updateContainerScheduling(entry.key, next->trigger);
      } else {
        nextTickForContainer.erase(entry.key);
      }
    }
  }
  void drainFromCurrentContainer(ChunkTicks &current, std::int64_t gameTime,
                                 int maxTicks) {
    if (!canScheduleMoreTicks(maxTicks))
      return;
    const QueuedTick<Target> *nextFromNextContainer =
        containersToTick.empty() ? nullptr
                                 : containersToTick.front().container->peek();
    while (canScheduleMoreTicks(maxTicks)) {
      const QueuedTick<Target> *next = current.peek();
      // 对应 ScheduledTick.INTRA_TICK_DRAIN_ORDER.compare(next, nextOfNext) > 0：
      // 若当前区块的下一条优先级低于其他待处理区块的堆顶，则停止连续排空并重新参与跨区块堆排序。
      if (!next || next->trigger > gameTime ||
          (nextFromNextContainer &&
           QueuedIntraOrder<Target>{}(*next, *nextFromNextContainer)))
        break;
      toRunThisTick.push_back(*next);
      current.poll();
    }
  }
  void rescheduleLeftoverContainers() {
    // 对应 LevelTicks.rescheduleLeftoverContainers：原地遍历本刻未排空的容器，写回它们新的堆顶触发时间。
    for (const Entry &entry : containersToTick) {
      const QueuedTick<Target> *head = entry.container->peek();
      if (head)
        updateContainerScheduling(entry.key, head->trigger);
    }
    containersToTick.clear();
  }

public:
  // 对应 LevelTicks.clearArea(BoundingBox)：清理 [minPos, maxPos] 闭区间内的堆条目与本刻待执行条目，
  // 通过 preservePending 回调重保留区块尚未解包的存档刻去重键，并在堆变化时触发 onChunkMutated。
  template <class PreservePending = std::nullptr_t,
            class OnChunkMutated = std::nullptr_t>
  std::size_t clearInBox(Pos minPos, Pos maxPos,
                         PreservePending &&preservePending = nullptr,
                         OnChunkMutated &&onChunkMutated = nullptr) {
    const int loX = std::min(minPos.x, maxPos.x);
    const int loY = std::min(minPos.y, maxPos.y);
    const int loZ = std::min(minPos.z, maxPos.z);
    const int hiX = std::max(minPos.x, maxPos.x);
    const int hiY = std::max(minPos.y, maxPos.y);
    const int hiZ = std::max(minPos.z, maxPos.z);
    const auto isInside = [&](Pos p) noexcept {
      return p.x >= loX && p.x <= hiX && p.y >= loY && p.y <= hiY &&
             p.z >= loZ && p.z <= hiZ;
    };

    std::size_t removed = 0;
    const int minCx = loX >> 4;
    const int maxCx = hiX >> 4;
    const int minCz = loZ >> 4;
    const int maxCz = hiZ >> 4;
    for (int cx = minCx; cx <= maxCx; ++cx) {
      for (int cz = minCz; cz <= maxCz; ++cz) {
        const std::uint64_t key = packChunkKey(cx, cz);
        auto *containerPtr = containers.find(key);
        if (!containerPtr || !*containerPtr)
          continue;
        ChunkTicks &container = **containerPtr;
        const std::size_t before = container.heap.size();
        if (before == 0)
          continue;
        std::erase_if(container.heap, [&](const QueuedTick<Target> &entry) {
          if (!isInside(unpackTickPos(entry.packedPos)))
            return false;
          container.ticksPerPosition.erase({entry.packedPos, entry.target});
          return true;
        });
        if (container.heap.size() != before) {
          removed += before - container.heap.size();
          std::make_heap(container.heap.begin(), container.heap.end(),
                         QueuedDrainOrder<Target>{});
          if constexpr (!std::is_null_pointer_v<
                            std::decay_t<PreservePending>>) {
            preservePending(cx, cz, [&](Pos pos, const Target *target) {
              if (target)
                (void)container.reserveKey(pos, target);
            });
          }
          if (const auto *newTop = container.peek()) {
            updateContainerScheduling(key, newTop->trigger);
          } else {
            nextTickForContainer.erase(key);
          }
          if constexpr (!std::is_null_pointer_v<
                            std::decay_t<OnChunkMutated>>) {
            onChunkMutated(cx, cz);
          }
        }
      }
    }
    const std::size_t beforeRun = toRunThisTick.size();
    std::erase_if(toRunThisTick, [&](const QueuedTick<Target> &entry) {
      return isInside(unpackTickPos(entry.packedPos));
    });
    if (toRunThisTick.size() != beforeRun) {
      removed += beforeRun - toRunThisTick.size();
      if (toRunSetBuilt) {
        toRunSetBuilt = false;
        toRunThisTickSet.clear();
      }
    }
    return removed;
  }
  void compactContainers() {
    containers.forEach(
        [](std::uint64_t, ChunkTicks *container) { container->compact(); });
    if (toRunThisTick.empty() && toRunThisTickSet.capacity() > 1024) {
      toRunThisTickSet.release();
      toRunSetBuilt = false;
    }
  }
  void cleanupAfterTick() {
    toRunThisTick.clear();
    containersToTick.clear();
    toRunThisTickSet.clear();
    toRunSetBuilt = false;
  }
};

using BlockTickQueue = TickQueueOf<Block>;

} // namespace tuff
