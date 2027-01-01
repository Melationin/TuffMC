#include "../runtime/worker.hpp"
#include <atomic>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace std::chrono_literals;
using tuff::plugin::Worker;
using Clock = std::chrono::steady_clock;

void check(bool ok) {
  if (!ok)
    throw std::runtime_error("worker test failed");
}

template <class Predicate> void until(Predicate ready) {
  auto deadline = Clock::now() + 3s;
  while (!ready()) {
    check(Clock::now() < deadline);
    std::this_thread::sleep_for(1ms);
  }
}

struct Gate {
  std::atomic<bool> entered{}, release{}, observed{}, returned{};
  bool cooperate = false;
  Worker *worker = nullptr;
  std::atomic<bool> rejected{};
};

TpStatus TP_CALL done(void *, uint64_t, TpStatus, TpString) { return TP_OK; }

TpStatus TP_CALL block(void *ctx, TpString, char *, uint32_t *size,
                       int (*cancelled)(void *), void *token) {
  auto &g = *static_cast<Gate *>(ctx);
  if (g.worker) {
    uint64_t id;
    g.worker->pump();
    g.rejected = g.worker->submit(1, {}, block, done, ctx, &id) == TP_WRONG_THREAD &&
                 !g.worker->drain(1);
  }
  g.entered = true;
  while (!g.release) {
    if (cancelled(token)) {
      g.observed = true;
      if (g.cooperate)
        break;
    }
    std::this_thread::sleep_for(1ms);
  }
  *size = 0;
  g.returned = true;
  return TP_OK;
}

TpStatus TP_CALL echo(void *, TpString input, char *out, uint32_t *size,
                      int (*)(void *), void *) {
  if (input.size > *size)
    return TP_SHORT;
  if (input.size)
    std::memcpy(out, input.data, input.size);
  *size = input.size;
  return TP_OK;
}

TpStatus TP_CALL oversized(void *, TpString, char *, uint32_t *size,
                           int (*)(void *), void *) {
  ++*size;
  return TP_OK;
}

TpStatus TP_CALL fail(void *, TpString, char *, uint32_t *, int (*)(void *), void *) {
  throw std::runtime_error("work");
}

void order() {
  Gate first;
  auto main = std::this_thread::get_id();
  std::vector<uint64_t> calls;
  uint64_t a, b, c, other, bad = 0, fault = 0;
  Worker w([&](uint64_t owner, TpDoneFn fn, void *user, uint64_t id, TpStatus rc, TpString out) {
    check(std::this_thread::get_id() == main && fn == done && user == &first);
    check(owner == (id == other ? 2u : 1u));
    check(rc == (id == bad ? TP_SHORT : id == fault ? TP_FAULT : TP_OK));
    check(std::string(out.data, out.size) == (id == b ? std::string("a\0c", 3) : ""));
    calls.push_back(id);
    if (id == a) {
      w.pump();
      check(w.cancel(1, c));
    }
  });
  first.worker = &w;
  check(w.submit(1, {}, block, done, &first, &a) == TP_OK);
  until([&] { return first.entered.load(); });
  check(first.rejected);
  char data[] = "a\0c";
  check(w.submit(1, {data, 3}, echo, done, &first, &b) == TP_OK);
  data[0] = 'z';
  check(w.submit(1, {}, echo, done, &first, &c) == TP_OK);
  check(w.submit(2, {}, echo, done, &first, &other) == TP_OK);
  check(!w.cancel(2, b) && calls.empty());
  until([&] { w.pump(); return !w.pending(2); });
  check(calls == std::vector<uint64_t>{other} && w.pending(1) == 3);
  first.release = true;
  check(w.submit(1, {}, oversized, done, &first, &bad) == TP_OK);
  check(w.submit(1, {}, fail, done, &first, &fault) == TP_OK);
  until([&] { w.pump(); return !w.pending(1); });
  w.pump();
  check(calls == std::vector<uint64_t>{other, a, b, bad, fault});
}

void limits() {
  size_t calls = 0;
  Worker w([&](auto...) { ++calls; });
  uint64_t id = 0;
  check(w.submit(1, {nullptr, 1}, echo, done, nullptr, &id) == TP_INVALID);
  check(w.submit(1, {"", Worker::maxBytes + 1}, echo, done, nullptr, &id) == TP_INVALID);
  check(w.submit(1, {}, nullptr, done, nullptr, &id) == TP_INVALID);
  check(w.submit(1, {}, echo, nullptr, nullptr, &id) == TP_INVALID);
  check(w.submit(1, {}, echo, done, nullptr, nullptr) == TP_INVALID);
  for (size_t i = 0; i < Worker::capacity; ++i) {
    auto owner = i / Worker::perOwner + 1;
    check(w.submit(owner, {}, echo, done, nullptr, &id) == TP_OK && id == i + 1);
    if ((i + 1) % Worker::perOwner == 0)
      check(w.submit(owner, {}, echo, done, nullptr, &id) == TP_BUSY);
  }
  check(w.submit(100, {}, echo, done, nullptr, &id) == TP_BUSY);
  w.pump();
  check(calls <= Worker::pumpBudget);
  until([&] { w.pump(); return calls == Worker::capacity; });
  check(w.submit(100, {}, echo, done, nullptr, &id) == TP_OK && w.drain(100));
}

void cancellation() {
  Gate active, queued;
  active.cooperate = true;
  Worker w([](auto...) { check(false); });
  uint64_t id, next;
  check(w.submit(1, {}, block, done, &active, &id) == TP_OK);
  until([&] { return active.entered.load(); });
  check(w.submit(1, {}, block, done, &queued, &next) == TP_OK);
  check(w.cancel(1, next) && !w.cancel(1, next));
  check(w.cancel(1, id) && !w.cancel(1, id));
  check(w.drain(1) && active.observed && !queued.entered);
  w.pump();
  check(!w.pending(1) && w.stale() == 1);

  Gate last;
  last.cooperate = true;
  check(w.submit(3, {}, echo, done, nullptr, &id) == TP_OK);
  check(w.submit(3, {}, block, done, &last, &next) == TP_OK);
  until([&] { return last.entered.load(); }); // preceding result is ready
  check(w.drain(3) && last.observed && w.stale() == 3);
  w.pump();
}

void revokeBatch() {
  Gate last;
  last.cooperate = true;
  uint64_t a, b, c;
  size_t calls = 0;
  Worker w([&](uint64_t owner, TpDoneFn, void *, uint64_t id, TpStatus, TpString) {
    ++calls;
    check(id == a && w.cancel(owner, b));
    check(!w.drain(owner)); // never report success inside the current lease
  });
  check(w.submit(4, {}, echo, done, nullptr, &a) == TP_OK);
  check(w.submit(4, {}, echo, done, nullptr, &b) == TP_OK);
  check(w.submit(4, {}, block, done, &last, &c) == TP_OK);
  until([&] { return last.entered.load(); });
  w.pump();
  check(w.drain(4) && last.observed && w.stale() == 2 && calls == 1);
}

TpStatus TP_CALL tls(void *ctx, TpString, char *, uint32_t *size,
                     int (*)(void *), void *) {
  struct Cleanup {
    Gate *gate;
    ~Cleanup() {
      gate->entered = true;
      while (!gate->release)
        std::this_thread::sleep_for(1ms);
      gate->returned = true;
    }
  };
  thread_local Cleanup onExit{static_cast<Gate *>(ctx)};
  *size = 0;
  return TP_OK;
}

void slowCleanup() {
  Gate g;
  auto start = Clock::now();
  {
    Worker w([](auto...) {});
    uint64_t id;
    check(w.submit(9, {}, tls, done, &g, &id) == TP_OK);
    until([&] { w.pump(); return !w.pending(9); });
    start = Clock::now();
  }
  check(Clock::now() - start < 1s && !g.returned);
  until([&] { return g.entered.load(); });
  g.release = true;
  until([&] { return g.returned.load(); });
}

void timeout() {
  // The host keeps this context alive even after the executor goes away.
  Gate stuck;
  auto start = Clock::now();
  {
    Worker w([](auto...) { check(false); });
    uint64_t id;
    check(w.submit(7, {}, block, done, &stuck, &id) == TP_OK);
    until([&] { return stuck.entered.load(); });
    start = Clock::now();
    check(!w.drain(7) && w.pending(7) == 1 && w.drain(8));
  }
  check(Clock::now() - start < 1s && stuck.observed && !stuck.returned);
  stuck.release = true;
  until([&] { return stuck.returned.load(); });
}
} // namespace

int main() {
  order();
  limits();
  cancellation();
  revokeBatch();
  slowCleanup();
  timeout();
}
