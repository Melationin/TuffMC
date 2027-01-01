#include "worker.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <list>
#include <mutex>
#include <string>
#include <utility>

namespace tuff::plugin {
namespace {
using namespace std::chrono_literals;
constexpr auto grace = 50ms;
struct Job {
  uint64_t owner, id;
  TpWorkFn work;
  TpDoneFn done;
  void *user;
  std::string input;
  std::array<char, Worker::maxBytes> output{};
  uint32_t size = Worker::maxBytes;
  TpStatus status = TP_FAULT;
  std::atomic<bool> cancelled{false};
  enum { queued, running, ready } phase = queued;

  static int TP_CALL poll(void *ctx) {
    return static_cast<Job *>(ctx)->cancelled.load();
  }

  void execute() noexcept {
    try {
      status = work(user, {input.data(), static_cast<uint32_t>(input.size())},
                    output.data(), &size, poll, this);
      if (size > output.size() && status == TP_OK)
        status = TP_SHORT;
    } catch (...) {
      status = TP_FAULT;
    }
    if (status != TP_OK)
      size = 0;
  }
};
} // namespace

// Only this state is retained by detached threads. It never owns the host
// dispatch closure. A running list node stays pinned until execute returns.
struct Worker::State {
  std::mutex mutex;
  std::condition_variable changed;
  std::list<Job> jobs;
  size_t discarded = 0;
  bool stopping = false;

  size_t count(uint64_t owner) const {
    return std::count_if(jobs.begin(), jobs.end(),
                         [=](const Job &job) { return job.owner == owner; });
  }

  void revoke(std::list<Job>::iterator it) {
    if (it->phase == Job::running) {
      it->cancelled = true;
    } else {
      if (it->phase == Job::ready)
        ++discarded;
      jobs.erase(it);
    }
  }

  void run() {
    std::unique_lock lock(mutex);
    while (!stopping) {
      // At most one other thread can be executing. Skip its owner's backlog
      // without holding up unrelated generations.
      auto busy = std::find_if(jobs.begin(), jobs.end(),
                               [](const Job &j) { return j.phase == Job::running; });
      auto it = std::find_if(jobs.begin(), jobs.end(), [&](const Job &j) {
        return j.phase == Job::queued && (busy == jobs.end() || j.owner != busy->owner);
      });
      if (it == jobs.end()) {
        changed.wait(lock);
        continue;
      }
      it->phase = Job::running;
      Job &job = *it;
      lock.unlock();
      job.execute();
      lock.lock();
      if (job.cancelled) {
        ++discarded;
        jobs.erase(it);
      } else {
        job.phase = Job::ready;
      }
      changed.notify_all();
    }
  }
};

Worker::Worker(Dispatch dispatch)
    : state_(std::make_shared<State>()), dispatch_(std::move(dispatch)) {}

Worker::~Worker() { stop(); }

void Worker::stop() {
  auto &s = *state_;
  std::unique_lock lock(s.mutex);
  s.stopping = true;
  for (auto it = s.jobs.begin(); it != s.jobs.end();)
    s.revoke(it++);
  s.changed.notify_all();
  lock.unlock();
  // A plugin TLS destructor may still block after its last job has returned.
  // Both threads share a single shutdown deadline.
  const auto deadline = std::chrono::steady_clock::now() + grace;
  for (auto &thread : threads_) {
    if (!thread.handle.joinable())
      continue;
    if (thread.exited.wait_until(deadline) == std::future_status::ready)
      thread.handle.join();
    else
      thread.handle.detach();
  }
}

TpStatus Worker::submit(uint64_t owner, TpString input, TpWorkFn work, TpDoneFn done,
                        void *user, uint64_t *id) {
  if (std::this_thread::get_id() != main_)
    return TP_WRONG_THREAD;
  if (!id || !work || !done || !dispatch_ || (!input.data && input.size) || input.size > maxBytes)
    return TP_INVALID;
  auto &s = *state_;
  std::lock_guard lock(s.mutex);
  if (s.jobs.size() >= capacity || s.count(owner) >= perOwner || next_ == UINT64_MAX)
    return TP_BUSY;
  try {
    for (auto &thread : threads_) {
      if (thread.handle.joinable())
        continue;
      std::promise<void> exit;
      thread.exited = exit.get_future();
      thread.handle = std::thread([state = state_, signal = std::move(exit)]() mutable {
        signal.set_value_at_thread_exit();
        state->run();
      });
    }
    s.jobs.emplace_back(owner, next_ + 1, work, done, user,
                        std::string(input.data ? input.data : "", input.size));
  } catch (...) {
    return TP_BUSY;
  }
  *id = ++next_;
  s.changed.notify_one();
  return TP_OK;
}

void Worker::pump() {
  if (std::this_thread::get_id() != main_ || pumping_)
    return;
  auto &s = *state_;
  std::unique_lock lock(s.mutex);
  // Snapshot IDs only. A callback can revoke other jobs in this batch.
  std::array<uint64_t, pumpBudget> batch;
  size_t n = 0;
  for (const auto &job : s.jobs)
    if (job.phase == Job::ready) {
      batch[n++] = job.id;
      if (n == batch.size())
        break;
    }
  for (size_t i = 0; i < n; ++i) {
    auto it = std::find_if(s.jobs.begin(), s.jobs.end(),
                           [&](const Job &job) { return job.id == batch[i]; });
    if (it == s.jobs.end())
      continue;
    std::list<Job> lease;
    lease.splice(lease.end(), s.jobs, it);
    auto &job = lease.front();
    lock.unlock();
    pumping_ = true;
    dispatchOwner_ = job.owner;
    try {
      dispatch_(job.owner, job.done, job.user, job.id, job.status, {job.output.data(), job.size});
    } catch (...) {
      pumping_ = false;
      throw;
    }
    pumping_ = false;
    lock.lock();
  }
}

bool Worker::cancel(uint64_t owner, uint64_t id) {
  if (std::this_thread::get_id() != main_)
    return false;
  auto &s = *state_;
  std::lock_guard lock(s.mutex);
  auto it = std::find_if(s.jobs.begin(), s.jobs.end(),
                         [=](const Job &j) { return j.owner == owner && j.id == id; });
  if (it == s.jobs.end() || it->cancelled)
    return false;
  s.revoke(it);
  return true;
}

bool Worker::drain(uint64_t owner) {
  if (std::this_thread::get_id() != main_)
    return false;
  auto &s = *state_;
  std::unique_lock lock(s.mutex);
  for (auto it = s.jobs.begin(); it != s.jobs.end();) {
    auto current = it++;
    if (current->owner == owner)
      s.revoke(current);
  }
  if (pumping_ && dispatchOwner_ == owner)
    return false;
  return s.changed.wait_for(lock, grace, [&] { return !s.count(owner); });
}

size_t Worker::pending(uint64_t owner) const {
  std::lock_guard lock(state_->mutex);
  return state_->count(owner);
}

size_t Worker::stale() const {
  std::lock_guard lock(state_->mutex);
  return state_->discarded;
}
} // namespace tuff::plugin
