#pragma once

#include <tuff_plugin/abi.h>

#include <functional>
#include <list>
#include <string_view>
#include <type_traits>
#include <utility>

namespace tp {
namespace detail {
template<class T> struct Entry;

template<class F>
TpStatus guard(F &&fn) noexcept {
  try {
    return fn();
  } catch (...) {
    return TP_FAULT;
  }
}

inline TpStatus check(const TpHeader &header, uint32_t size, uint32_t minimum = TP_ABI_MINOR) {
  if (header.size < size) return TP_SHORT;
  if (header.major != TP_ABI_MAJOR || header.minor < minimum) return TP_UNSUPPORTED;
  return TP_OK;
}

template<size_t N>
constexpr TpString literal(const char (&text)[N]) {
  static_assert(N - 1 <= UINT32_MAX);
  return {text, N - 1};
}

inline TpStatus send(void *context, decltype(TpInvocation::reply) fn, std::string_view text) {
  if (!fn) return TP_UNSUPPORTED;
  if (text.size() > UINT32_MAX) return TP_INVALID;
  return fn(context, {text.data(), static_cast<uint32_t>(text.size())});
}
} // namespace detail

// Borrowed for the duration of the command only.
class Invocation {
  const TpInvocation &call_;
public:
  explicit Invocation(const TpInvocation &call) : call_(call) {}
  TpHandle actor() const { return call_.actor; }
  std::string_view args() const {
    return call_.args.size ? std::string_view(call_.args.data, call_.args.size) : std::string_view{};
  }
  TpStatus reply(std::string_view text) const {
    return detail::send(call_.context, call_.reply, text);
  }
};

struct Command {
  std::string_view name, alias, permission;
  uint32_t argKind = TP_ARG_NONE;
  uint32_t permissionDefault = TP_DEFAULT_DENY;
};

class Plugin {
  template<class T> friend struct detail::Entry;
  TpHost host_{};
  using Handler = std::function<TpStatus(Invocation)>;
  using Task = std::function<TpStatus()>;
  // The host copies command strings synchronously. Registered user pointers
  // must stay stable until host revocation, even during other registrations.
  std::list<Handler> commands_;
  using Listener = std::function<TpStatus(const TpEvent &)>;
  std::list<Listener> listeners_;
  struct Job {
    Plugin *owner;
    Task call;
    bool periodic;
    uint64_t token = 0;
    bool running = false, cancelled = false;
  };
  std::list<Job> tasks_;

  static TpStatus TP_CALL invoke(void *user, const TpInvocation *call) noexcept {
    if (!user || !call || (!call->args.data && call->args.size)) return TP_INVALID;
    return detail::guard([&] { return (*static_cast<Handler *>(user))(Invocation(*call)); });
  }

  static TpStatus TP_CALL tick(void *user) noexcept {
    if (!user) return TP_INVALID;
    auto &job = *static_cast<Job *>(user);
    job.running = true;
    const auto status = detail::guard([&] { return job.call(); });
    job.running = false;
    // Self-cancellation must not destroy the callable on its own stack.
    if (!job.periodic || job.cancelled)
      job.owner->tasks_.remove_if([user](const Job &item) { return &item == user; });
    return status;
  }

protected:
  Plugin() = default;
  const TpHost &api() const noexcept { return host_; }
  Plugin(const Plugin &) = delete;
  Plugin &operator=(const Plugin &) = delete;
  ~Plugin() = default;

  TpStatus command(Command spec, Handler handler) {
    if (!host_.command) return TP_UNSUPPORTED;
    if (!handler || spec.name.size() > UINT32_MAX || spec.alias.size() > UINT32_MAX ||
        spec.permission.size() > UINT32_MAX) return TP_INVALID;
    const auto borrow = [](std::string_view text) -> TpString {
      return {text.data(), static_cast<uint32_t>(text.size())};
    };
    auto it = commands_.insert(commands_.end(), std::move(handler));
    const TpCommand entry{borrow(spec.name), borrow(spec.alias), borrow(spec.permission),
                          spec.argKind, spec.permissionDefault, invoke, &*it};
    const auto status = host_.command(host_.context, &entry);
    if (status != TP_OK) commands_.erase(it);
    return status;
  }

  // The callback and any captures live until disable. Revocation can occur
  // while the host is delivering a snapshot, so never erase a live listener.
  TpStatus listen(uint32_t kind, Listener handler, uint32_t priority = TP_NORMAL,
                  uint32_t flags = 0, uint64_t *out = nullptr) {
    if (!host_.listen) return TP_UNSUPPORTED;
    if (!handler) return TP_INVALID;
    auto it = listeners_.insert(listeners_.end(), std::move(handler));
    uint64_t token{};
    auto status = host_.listen(host_.context, kind, 1, priority, flags,
        [](void *ptr, const TpEvent *event) noexcept -> TpStatus {
          if (!ptr || !event) return TP_INVALID;
          return detail::guard([&] { return (*static_cast<Listener *>(ptr))(*event); });
        }, &*it, &token);
    if (status != TP_OK) listeners_.erase(it);
    else if (out) *out = token;
    return status;
  }

  TpStatus schedule(uint64_t delay, uint64_t period, Task task, uint64_t &token) {
    if (!host_.schedule) return TP_UNSUPPORTED;
    if (!task) return TP_INVALID;
    auto it = tasks_.insert(tasks_.end(), Job{this, std::move(task), period != 0});
    const auto status = host_.schedule(host_.context, delay, period, tick, &*it, &token);
    if (status != TP_OK) tasks_.erase(it);
    else it->token = token;
    return status;
  }

  TpStatus cancel(uint64_t token) {
    if (!host_.cancel) return TP_UNSUPPORTED;
    const auto result = host_.cancel(host_.context, token);
    if (result == TP_OK) {
      for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
        if (it->token != token) continue;
        if (it->running) it->cancelled = true;
        else tasks_.erase(it);
        break;
      }
    }
    return result;
  }

  TpStatus log(std::string_view text) const {
    return detail::send(host_.context, host_.log, text);
  }

  TpStatus hasCapability(std::string_view name) const {
    return detail::send(host_.context, host_.has_capability, name);
  }

  TpStatus message(TpHandle player, std::string_view text) const {
    if (!host_.message) return TP_UNSUPPORTED;
    if (text.size() > UINT32_MAX) return TP_INVALID;
    return host_.message(host_.context, player, {text.data(), static_cast<uint32_t>(text.size())});
  }

  TpStatus block(TpHandle world, int32_t x, int32_t y, int32_t z,
                 char *buffer, uint32_t &capacity) const {
    if (!host_.block) return TP_UNSUPPORTED;
    return host_.block(host_.context, world, x, y, z, buffer, &capacity);
  }

  // Enumeration is synchronous. Player views expire when the visitor returns.
  template<class F>
  TpStatus players(F visitor) const {
    if (!host_.players) return TP_UNSUPPORTED;
    return host_.players(host_.context, [](void *user, const TpPlayer *player) noexcept -> TpStatus {
      if (!user || !player) return TP_INVALID;
      return detail::guard([&] { return (*static_cast<F *>(user))(*player); });
    }, &visitor);
  }

public:
  TpStatus onLoad() { return TP_OK; }
  TpStatus onEnable() { return TP_OK; }
  TpStatus onDisable() { return TP_OK; }
};

namespace detail {
template<class T>
struct Entry {
  static_assert(std::is_base_of_v<Plugin, T> && std::is_nothrow_destructible_v<T>);

  static TpStatus TP_CALL create(const TpHost *host, void **out) noexcept {
    if (!out) return TP_INVALID;
    *out = nullptr;
    if (!host) return TP_INVALID;
    auto status = check(host->header, sizeof(TpHost));
    if (status != TP_OK) return status;
    return guard([&] {
      auto *instance = new T;
      instance->host_ = *host;
      *out = instance;
      return TP_OK;
    });
  }

  template<auto Method>
  static TpStatus TP_CALL call(void *instance) noexcept {
    if (!instance) return TP_INVALID;
    return guard([&] { return (static_cast<T *>(instance)->*Method)(); });
  }

  static void TP_CALL destroy(void *instance) noexcept { delete static_cast<T *>(instance); }

  static TpStatus query(const TpHeader *host, TpPlugin *out, uint32_t capacity,
                        TpString id, TpString version) noexcept {
    if (!host || !out) return TP_INVALID;
    auto status = check(*host, sizeof(TpHeader));
    if (status != TP_OK) return status;
    if (capacity < sizeof(TpPlugin)) return TP_SHORT;
    *out = {{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpPlugin)}, id, version, create,
            call<&T::onLoad>, call<&T::onEnable>, call<&T::onDisable>, destroy};
    return TP_OK;
  }
};
} // namespace detail
} // namespace tp

// Define once per module. Require string literals with library lifetime.
#define TUFF_PLUGIN_ENTRY(Type, Id, Version)                                         \
  extern "C" TP_EXPORT TpStatus TP_CALL tuff_plugin_query_v1(                         \
      const TpHeader *host, TpPlugin *out, uint32_t capacity) {                       \
    return ::tp::detail::Entry<Type>::query(host, out, capacity,                      \
                                             ::tp::detail::literal("" Id),            \
                                             ::tp::detail::literal("" Version));      \
  }
