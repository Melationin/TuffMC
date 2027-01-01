#pragma once
#include "instance.hpp"
#include <stdexcept>

namespace tuff::plugin {
// While a plugin is visiting a snapshot, even indirect service calls must
// not invalidate objects used by the visitor or re-enter world mutation.
inline thread_local unsigned borrowedDepth = 0;
struct BorrowScope {
  BorrowScope() { ++borrowedDepth; }
  ~BorrowScope() { --borrowedDepth; }
};
template<class Fn> TpStatus access(void *ctx, bool writing, Fn &&fn) noexcept {
  auto *owner = Instance::current_;
  if (!owner) return TP_WRONG_THREAD;
  if (owner->api_.context != ctx) return TP_STALE;
  if (!owner->readable()) return TP_WRONG_PHASE;
  if (writing) {
    if (owner->phase_ != Instance::Phase::Active) return TP_WRONG_PHASE;
    if (borrowedDepth || owner->event_) return TP_DENIED;
  }
  BorrowScope lock;
  try {
    return fn(owner->game_, owner->id());
  } catch (const std::invalid_argument &) {
    return TP_INVALID;
  } catch (...) {
    return TP_FAULT;
  }
}
} // namespace tuff::plugin
