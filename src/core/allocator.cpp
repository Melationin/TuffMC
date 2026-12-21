#include "tuff/core/allocator.hpp"
#include <cstdlib>
#if defined(TUFF_USE_JEMALLOC) && !defined(_WIN32)
#include <sys/types.h>
#endif
#ifdef TUFF_COUNT_ALLOCATIONS
#include <atomic>
namespace {
std::atomic<std::size_t> allocations{0}, requestedBytes{0};
}
tuff::memory::AllocationCounts tuff::memory::allocationCounts() noexcept {
  return {allocations.load(std::memory_order_relaxed),
          requestedBytes.load(std::memory_order_relaxed)};
}
#endif

void tuff::memory::configureServerAllocator(std::int64_t dirtyDecayMs,
                                            std::int64_t muzzyDecayMs) noexcept {
#if defined(TUFF_USE_JEMALLOC) && !defined(_WIN32)
  // Respect explicit operator tuning via jemalloc environment variables.
  if (std::getenv("MALLOC_CONF") != nullptr ||
      std::getenv("JE_MALLOC_CONF") != nullptr) {
    return;
  }
  if (dirtyDecayMs >= -1) {
    ssize_t decay = static_cast<ssize_t>(dirtyDecayMs);
    (void)je_mallctl("arenas.dirty_decay_ms", nullptr, nullptr, &decay,
                     sizeof(decay));
#ifdef MALLCTL_ARENAS_ALL
    (void)je_mallctl("arena.4096.dirty_decay_ms", nullptr, nullptr, &decay,
                     sizeof(decay));
#endif
  }
  if (muzzyDecayMs >= -1) {
    ssize_t decay = static_cast<ssize_t>(muzzyDecayMs);
    (void)je_mallctl("arenas.muzzy_decay_ms", nullptr, nullptr, &decay,
                     sizeof(decay));
#ifdef MALLCTL_ARENAS_ALL
    (void)je_mallctl("arena.4096.muzzy_decay_ms", nullptr, nullptr, &decay,
                     sizeof(decay));
#endif
  }
  bool enableBg = true;
  (void)je_mallctl("background_thread", nullptr, nullptr, &enableBg,
                   sizeof(enableBg));
#else
  (void)dirtyDecayMs;
  (void)muzzyDecayMs;
#endif
}

namespace {
void *checked(std::size_t n, std::size_t a = alignof(std::max_align_t)) {
  for (;;) {
    if (auto p = tuff::memory::allocate(n, a)) {
#ifdef TUFF_COUNT_ALLOCATIONS
      allocations.fetch_add(1, std::memory_order_relaxed);
      requestedBytes.fetch_add(n, std::memory_order_relaxed);
#endif
      return p;
    }
    auto handler = std::get_new_handler();
    if (!handler)
      throw std::bad_alloc();
    handler();
  }
}
} // namespace
void *operator new(std::size_t n) { return checked(n); }
void *operator new[](std::size_t n) { return checked(n); }
void operator delete(void *p) noexcept { tuff::memory::release(p); }
void operator delete[](void *p) noexcept { tuff::memory::release(p); }
void operator delete(void *p, std::size_t) noexcept {
  tuff::memory::release(p);
}
void operator delete[](void *p, std::size_t) noexcept {
  tuff::memory::release(p);
}
void *operator new(std::size_t n, const std::nothrow_t &) noexcept {
  try {
    return checked(n);
  } catch (...) {
    return nullptr;
  }
}
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept {
  try {
    return checked(n);
  } catch (...) {
    return nullptr;
  }
}
void operator delete(void *p, const std::nothrow_t &) noexcept {
  tuff::memory::release(p);
}
void operator delete[](void *p, const std::nothrow_t &) noexcept {
  tuff::memory::release(p);
}
void *operator new(std::size_t n, std::align_val_t a) {
  return checked(n, static_cast<std::size_t>(a));
}
void *operator new[](std::size_t n, std::align_val_t a) {
  return checked(n, static_cast<std::size_t>(a));
}
void operator delete(void *p, std::align_val_t a) noexcept {
  tuff::memory::release(p, static_cast<std::size_t>(a));
}
void operator delete[](void *p, std::align_val_t a) noexcept {
  tuff::memory::release(p, static_cast<std::size_t>(a));
}
void operator delete(void *p, std::size_t, std::align_val_t a) noexcept {
  tuff::memory::release(p, static_cast<std::size_t>(a));
}
void operator delete[](void *p, std::size_t, std::align_val_t a) noexcept {
  tuff::memory::release(p, static_cast<std::size_t>(a));
}
void *operator new(std::size_t n, std::align_val_t a,
                   const std::nothrow_t &) noexcept {
  try {
    return checked(n, static_cast<std::size_t>(a));
  } catch (...) {
    return nullptr;
  }
}
void *operator new[](std::size_t n, std::align_val_t a,
                     const std::nothrow_t &) noexcept {
  try {
    return checked(n, static_cast<std::size_t>(a));
  } catch (...) {
    return nullptr;
  }
}
void operator delete(void *p, std::align_val_t a,
                     const std::nothrow_t &) noexcept {
  tuff::memory::release(p, static_cast<std::size_t>(a));
}
void operator delete[](void *p, std::align_val_t a,
                       const std::nothrow_t &) noexcept {
  tuff::memory::release(p, static_cast<std::size_t>(a));
}
