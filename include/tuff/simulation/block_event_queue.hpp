#pragma once
// 方块事件队列（`BlockEventQueue`，零 World 依赖）：
// 合并原版 `ServerLevel.blockEvents`（按插入顺序维护的去重哈希集合）与
// `blockEventsToReschedule` 延期队列，支持区块/盒域清理与重入安全派发。
#include "parallel_hashmap/phmap.h"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/block_event.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <stdexcept>
#include <utility>
#include <vector>

namespace tuff {

class BlockEventQueue {
public:
  bool add(const BlockEvent &event) {
    if (!index_.insert(event).second)
      return false;
    try {
      order_.push_back(event);
    } catch (...) {
      index_.erase(event);
      throw;
    }
    return true;
  }

  bool enqueue(const BlockEvent &event) { return add(event); }

  bool removeFirst(BlockEvent &event) {
    if (order_.empty())
      return false;
    event = std::move(order_.front());
    order_.pop_front();
    index_.erase(event);
    return true;
  }

  bool empty() const noexcept { return order_.empty(); }
  std::size_t size() const noexcept { return order_.size(); }

  std::vector<BlockEvent> snapshot() const {
    return {order_.begin(), order_.end()};
  }

  bool hasPendingInChunk(std::uint64_t chunkKey) const noexcept {
    return hasQueuedInChunk(chunkKey) || hasDeferredInChunk(chunkKey);
  }

  bool hasQueuedInChunk(std::uint64_t chunkKey) const noexcept {
    for (const BlockEvent &event : order_) {
      if (chunkKeyForPos(event.pos) == chunkKey)
        return true;
    }
    return false;
  }

  bool hasDeferredInChunk(std::uint64_t chunkKey) const noexcept {
    for (const BlockEvent &event : toReschedule_) {
      if (chunkKeyForPos(event.pos) == chunkKey)
        return true;
    }
    return false;
  }

  std::size_t eraseInChunk(std::uint64_t chunkKey) {
    return eraseMatching([chunkKey](const BlockEvent &event) {
      return chunkKeyForPos(event.pos) == chunkKey;
    });
  }

  std::size_t eraseInBox(Pos minPos, Pos maxPos) {
    const int loX = std::min(minPos.x, maxPos.x);
    const int loY = std::min(minPos.y, maxPos.y);
    const int loZ = std::min(minPos.z, maxPos.z);
    const int hiX = std::max(minPos.x, maxPos.x);
    const int hiY = std::max(minPos.y, maxPos.y);
    const int hiZ = std::max(minPos.z, maxPos.z);
    return eraseMatching([&](const BlockEvent &event) {
      const Pos p = event.pos;
      return p.x >= loX && p.x <= hiX && p.y >= loY && p.y <= hiY &&
             p.z >= loZ && p.z <= hiZ;
    });
  }

  void clear() noexcept {
    order_.clear();
    index_.clear();
    toReschedule_.clear();
  }

  // 对应 ServerLevel.runBlockEvents：
  // 1) 从队头弹出并移除去重索引；
  // 2) 判 ready(e.pos)，未就绪则移入 toReschedule_；
  // 3) 调 dispatch(e)，返回 true 时立刻调 accepted(e)；
  // 4) 回调中新入队（包括同事件重新入队）的事件会在同一轮继续排空；
  // 5) 循环结束后把 toReschedule_ 重新 add 回队列并清空暂存表。
  template <class Ready, class Dispatch, class Accepted>
  void runEvents(Ready &&ready, Dispatch &&dispatch, Accepted &&accepted) {
    if (running_)
      throw std::logic_error("nested runEvents");
    running_ = true;
    struct Reset {
      bool &running;
      ~Reset() { running = false; }
    } reset{running_};

    // Retry any incomplete merge before dispatching a new round.
    restoreDeferred();
    try {
      BlockEvent e;
      while (removeFirst(e)) {
        if (!ready(e.pos)) {
          toReschedule_.push_back(e);
          continue;
        }
        if (dispatch(e))
          accepted(e);
      }
    } catch (...) {
      restoreDeferred();
      throw;
    }
    restoreDeferred();
  }

private:
  // May allocate. Only retire an entry after add succeeds or finds a duplicate.
  void restoreDeferred() {
    while (!toReschedule_.empty()) {
      add(toReschedule_.front());
      toReschedule_.pop_front();
    }
  }

  template <class Predicate> std::size_t eraseMatching(Predicate matches) {
    const auto removed = std::erase_if(order_, [&](const BlockEvent &event) {
      if (!matches(event))
        return false;
      index_.erase(event);
      return true;
    });
    return removed + std::erase_if(toReschedule_, matches);
  }

  bool running_ = false;
  std::deque<BlockEvent> order_;
  phmap::flat_hash_set<BlockEvent, BlockEventHash> index_;
  std::deque<BlockEvent> toReschedule_;
};

} // namespace tuff
