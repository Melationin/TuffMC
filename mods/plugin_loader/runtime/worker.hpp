#pragma once
#include <tuff_plugin/abi.h>
#include <functional>
#include <future>
#include <memory>
#include <thread>

namespace tuff::plugin {
// Construct and drive on the engine thread. owner identifies a single generation.
// The host closes admission before drain and retains the plugin, its user data
// and mapping until drain succeeds. cancel alone does not release a running lease.
class Worker {
public:
  using Dispatch = std::function<void(uint64_t, TpDoneFn, void *, uint64_t, TpStatus, TpString)>;
  static constexpr uint32_t maxBytes = 64 * 1024;
  static constexpr size_t perOwner = 16, capacity = 128, pumpBudget = 32;

  explicit Worker(Dispatch dispatch);
  ~Worker();
  Worker(const Worker &) = delete;
  Worker &operator=(const Worker &) = delete;

  TpStatus submit(uint64_t owner, TpString input, TpWorkFn work, TpDoneFn done,
                  void *user, uint64_t *id);
  void pump();
  bool drain(uint64_t owner);
  size_t pending(uint64_t owner) const;
  size_t stale() const;
  bool cancel(uint64_t owner, uint64_t id);

private:
  struct State;
  std::shared_ptr<State> state_;
  Dispatch dispatch_;
  const std::thread::id main_ = std::this_thread::get_id();
  struct Thread {
    std::thread handle;
    std::future<void> exited;
  };
  Thread threads_[2];
  uint64_t next_ = 0;
  bool pumping_ = false;
  uint64_t dispatchOwner_ = 0;
  void stop();
};
} // namespace tuff::plugin
