#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <stdexcept>
#include <unordered_map>

namespace tuff::plugin {
// Only the world thread dispatches jobs. Jobs may enqueue future jobs;
// a failed activation revokes every entry before another step is possible.
class Scheduler {
  using Key = std::pair<uint64_t, uint64_t>; // due step, registration order
  struct Job {
    uint64_t owner, period;
    std::function<void()> call;
  };
  std::map<Key, Job> due_;
  std::unordered_map<uint64_t, Key> tokens_;
  uint64_t clock_ = 0, next_ = 0;
  uint64_t after(uint64_t delay) const {
    if (delay > UINT64_MAX - clock_)
      throw std::overflow_error("task deadline overflow");
    return clock_ + std::max<uint64_t>(delay, 1);
  }

public:
  uint64_t add(uint64_t owner, uint64_t delay, uint64_t period,
               std::function<void()> call) {
    if (next_ == UINT64_MAX || due_.size() >= 65536 || period > UINT32_MAX)
      throw std::length_error("scheduler limit");
    const Key key{after(delay), ++next_};
    due_.emplace(key, Job{owner, period, std::move(call)});
    try {
      tokens_.emplace(next_, key);
    } catch (...) {
      due_.erase(key);
      throw;
    }
    return next_;
  }
  bool cancel(uint64_t owner, uint64_t token) {
    const auto it = tokens_.find(token);
    if (it == tokens_.end())
      return false;
    const auto task = due_.find(it->second);
    if (task->second.owner != owner)
      return false;
    due_.erase(task);
    tokens_.erase(it);
    return true;
  }
  void revoke(uint64_t owner) {
    std::erase_if(due_, [&](const auto &entry) {
      if (entry.second.owner != owner)
        return false;
      tokens_.erase(entry.first.second);
      return true;
    });
  }
  void step(size_t budget = 1024) {
    ++clock_;
    while (budget-- && !due_.empty() && due_.begin()->first.first <= clock_) {
      auto task = due_.extract(due_.begin());
      const auto token = task.key().second;
      // Reinsert before dispatch, so self-cancellation can erase the next run.
      auto call = task.mapped().call;
      if (const auto interval = task.mapped().period) {
        task.key().first = after(interval);
        tokens_.at(token) = task.key();
        due_.insert(std::move(task));
      } else {
        tokens_.erase(token);
      }
      call();
    }
  }
  size_t size() const noexcept { return due_.size(); }
};
} // namespace tuff::plugin
