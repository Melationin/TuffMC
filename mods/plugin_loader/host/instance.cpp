#include "instance.hpp"
#include "world.hpp"
#include "inventory.hpp"
#include "gui.hpp"
#include "server.hpp"
#include "entity.hpp"
#include "hub.hpp"
#include "edits.hpp"
#include "tuff/commands/command.hpp"
#include <atomic>
#include <iostream>

namespace tuff::plugin {
namespace {
// Opaque integer tokens are compared, never dereferenced. Do not reuse a
// cancelled invocation's context even if the allocator reuses the address.
uintptr_t cookie() {
  static std::atomic<uintptr_t> next{1};
  auto n = next.load(std::memory_order_relaxed);
  do {
    if (!n || n == UINTPTR_MAX)
      throw std::overflow_error("plugin callback tokens exhausted");
  } while (!next.compare_exchange_weak(n, n + 1, std::memory_order_relaxed));
  return n;
}
std::string copyText(TpString text, size_t limit = 4096) {
  if (text.size > limit || (!text.data && text.size))
    throw std::invalid_argument("invalid string buffer");
  return text.size ? std::string(text.data, text.size) : std::string{};
}
void requireOk(TpStatus status, const char *operation) {
  if (status != TP_OK)
    throw std::runtime_error(std::string(operation) + " failed (" + std::to_string(status) + ")");
}
} // namespace

thread_local Instance *Instance::current_ = nullptr;
struct Instance::Scope {
  Instance *previous = current_;
  explicit Scope(Instance &owner) { current_ = &owner; }
  ~Scope() { current_ = previous; }
};

Instance::Instance(const Package &p, const Library &library, command::Dispatcher &commands,
                   Game &game, Scheduler &tasks, Hub &hub, bool candidate)
    : candidate_(candidate), hub_(hub), storage_(hub.dir, p.id, candidate), package_(p), plugin_(library.descriptor()), game_(game), tasks_(tasks),
      roots_(commands), generation_(cookie()),
      api_{{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpHost)},
           reinterpret_cast<void *>(generation_), log, commandEntry, schedule,
           cancel, players, message, block, capability} { extend(); }

Instance::~Instance() { disable(); }

void Instance::activate(Instance *previous) {
  hub_.active.emplace(generation_, this);
  const auto replacing = previous ? previous->generation_ : 0;
  requireOk(hub_.services.begin(generation_, replacing), "service preparation");
  Scope scope(*this);
  requireOk(plugin_.create(&api_, &object_), "create");
  if (!object_)
    throw std::runtime_error("plugin returned a null instance");
  phase_ = Phase::Loading;
  requireOk(plugin_.load(object_), "load");
  phase_ = Phase::Enabling;
  requireOk(plugin_.enable(object_), "enable");
  if (failedRegistration_)
    throw std::runtime_error("invalid or incomplete registration");
  if (hub_.required.contains(id()) && !protector_)
    throw std::runtime_error("required guard has no veto listener");
  roots_.publish(previous ? &previous->roots_ : nullptr);
  if (previous) hub_.events.replaceOrder(replacing, generation_);
  requireOk(hub_.services.commit(generation_), "service publication");
  storage_.commit();
  candidate_ = false;
  phase_ = Phase::Active;
}

void Instance::retire() noexcept {
  if (phase_ == Phase::Closing || phase_ == Phase::Closed) return;
  wasActive_ = phase_ == Phase::Active;
  phase_ = Phase::Closing;
  releaseGui(api_.context);
  releaseServer(game_, generation_);
  releaseWorld(api_.context);
  hub_.services.revoke(generation_);
  hub_.failed.erase(generation_);
  hub_.events.revoke(generation_);
  hub_.active.erase(generation_);
  roots_.clear();
  tasks_.revoke(generation_);
}

void Instance::disable() noexcept {
  if (phase_ == Phase::Closed) return;
  retire();
  Scope scope(*this);
  if (wasActive_) {
    try {
      requireOk(plugin_.disable(object_), "disable");
    } catch (...) {
      std::cerr << "PLUGIN FAULT disable " << package_.id << std::endl;
    }
  }
  if (object_) {
    try {
      plugin_.destroy(object_);
    } catch (...) {
      std::cerr << "PLUGIN FAULT destroy " << package_.id << std::endl;
    }
    object_ = nullptr;
  }
  phase_ = Phase::Closed;
}

template<class Fn>
TpStatus Instance::checked(void *context, Fn &&fn) noexcept {
  auto *owner = current_;
  if (!owner)
    return TP_WRONG_THREAD;
  if (context != owner->api_.context)
    return TP_STALE;
  try {
    return fn(*owner);
  } catch (const std::invalid_argument &) {
    return TP_INVALID;
  } catch (...) {
    return TP_FAULT;
  }
}

bool Instance::readable() const {
  return phase_ == Phase::Enabling || phase_ == Phase::Active;
}

TpStatus Instance::log(void *ctx, TpString text) {
  return checked(ctx, [&](Instance &self) {
    const auto message = copyText(text);
    std::cout << "[plugin " << self.package_.id << "] " << message << std::endl;
    return TP_OK;
  });
}

TpStatus Instance::capability(void *ctx, TpString name) {
  return checked(ctx, [&](Instance &) {
    return supports(copyText(name, 128)) ? TP_OK : TP_UNSUPPORTED;
  });
}

TpStatus Instance::players(void *ctx, TpPlayerFn visit, void *user) {
  return checked(ctx, [&](Instance &self) {
    return self.readable() ? self.game_.players(visit, user) : TP_WRONG_PHASE;
  });
}

TpStatus Instance::block(void *ctx, TpHandle world, int32_t x, int32_t y,
                         int32_t z, char *buf, uint32_t *len) {
  return checked(ctx, [&](Instance &self) {
    return self.readable() ? self.game_.block(world, x, y, z, buf, len) : TP_WRONG_PHASE;
  });
}

TpStatus Instance::message(void *ctx, TpHandle player, TpString text) {
  return checked(ctx, [&](Instance &self) -> TpStatus {
    if (self.observing()) return TP_DENIED;
    return self.phase_ == Phase::Active
        ? self.game_.message(player, copyText(text)) : TP_WRONG_PHASE;
  });
}

TpStatus Instance::reply(void *invocation, TpString text) {
  auto *owner = current_;
  if (!owner)
    return TP_WRONG_THREAD;
  if (!invocation || owner->invocation_ != invocation)
    return TP_STALE;
  return checked(owner->api_.context, [&](Instance &self) -> TpStatus {
    auto line = copyText(text);
    if (!self.sender_.host) {
      std::cout << line << std::endl;
      return TP_OK;
    }
    return self.game_.message(self.sender_, line);
  });
}

int Instance::invoke(command::Source &source, std::string_view args,
                     TpCommandFn run, void *user) {
  if (phase_ != Phase::Active || invocation_)
    return 0;
  if (direct(source, true))
    sender_ = {};
  else if (!direct(source, false) || !(sender_ = game_.actor(source)).host)
    return 0;
  Scope scope(*this);
  invocation_ = reinterpret_cast<void *>(cookie());
  const TpInvocation call{sender_, borrow(args), invocation_, reply};
  auto start = Hub::Clock::now();
  TpStatus status = TP_FAULT;
  try {
    status = run(user, &call);
  } catch (...) {}
  invocation_ = nullptr;
  hub_.record(*this, start, status, "command");
  return status == TP_OK ? 1 : 0;
}

TpStatus Instance::commandEntry(void *ctx, const TpCommand *spec) {
  auto result = checked(ctx, [&](Instance &self) -> TpStatus {
    if (self.phase_ != Phase::Enabling)
      return TP_WRONG_PHASE;
    if (!spec || !spec->run || ++self.commands_ > 1024)
      return TP_INVALID;
    auto permission = copyText(spec->permission, 128);
    self.roots_.add(self.package_.id, *spec,
        [&self, permission, policy = spec->permission_default,
         kind = spec->arg_kind](const command::Source &s) {
          if (self.phase_ != Phase::Active || !self.game_.allowed(s, permission, policy))
            return false;
          using Arg = DirectCall::Parameter;
          DirectCall::expect(s, kind == TP_ARG_INTEGER ? Arg::Integer :
                                kind == TP_ARG_WORD ? Arg::Word :
                                kind == TP_ARG_GREEDY ? Arg::Text : Arg::None);
          return true;
        },
        [&self, run = spec->run, user = spec->user](command::Source &s, std::string_view args) {
          return self.invoke(s, args, run, user);
        });
    return TP_OK;
  });
  if (result != TP_OK && current_ && current_->api_.context == ctx &&
      current_->phase_ == Phase::Enabling)
    current_->failedRegistration_ = true;
  return result;
}

TpStatus Instance::schedule(void *ctx, uint64_t delay, uint64_t period,
                            TpTaskFn call, void *user, uint64_t *token) {
  const auto result = checked(ctx, [&](Instance &self) -> TpStatus {
    if (self.observing()) return TP_DENIED;
    if (!self.readable())
      return TP_WRONG_PHASE;
    if (!token || !call)
      return TP_INVALID;
    if (self.scheduled_ >= 1024)
      return TP_BUSY;
    *token = self.tasks_.add(self.generation_, delay, period, [&self, call, user, period] {
      if (self.phase_ != Phase::Active)
        return;
      if (!period)
        --self.scheduled_;
      Scope scope(self);
      auto start = Hub::Clock::now();
      TpStatus status = TP_FAULT;
      try { status = call(user); } catch (...) {}
      self.hub_.record(self, start, status, "task");
    });
    ++self.scheduled_;
    return TP_OK;
  });
  if (result != TP_OK && current_ && current_->api_.context == ctx &&
      current_->phase_ == Phase::Enabling)
    current_->failedRegistration_ = true;
  return result;
}

TpStatus Instance::cancel(void *ctx, uint64_t token) {
  return checked(ctx, [&](Instance &self) -> TpStatus {
    if (self.observing()) return TP_DENIED;
    if (!self.readable())
      return TP_WRONG_PHASE;
    if (!self.tasks_.cancel(self.generation_, token))
      return TP_STALE;
    --self.scheduled_;
    return TP_OK;
  });
}
TpStatus Instance::event(TpEventFn fn, void *user, const TpEvent &view) {
  if (phase_ != Phase::Active)
    return TP_STALE;
  Scope scope(*this);
  const auto *saved = event_;
  event_ = &view;
  TpStatus result = TP_FAULT;
  try {
    result = fn(user, &view);
  } catch (...) {}
  event_ = saved;
  return result;
}

TpStatus Instance::service(TpServiceFn fn, void *user, TpString in, char *out, uint32_t *size) {
  if (phase_ != Phase::Active) return TP_STALE;
  Scope scope(*this);
  auto start = Hub::Clock::now();
  TpStatus result = TP_FAULT;
  try { result = fn(user, in, out, size); } catch (...) {}
  hub_.record(*this, start, result, "service");
  return result;
}

void Instance::complete(TpDoneFn fn, void *user, uint64_t token, TpStatus result, TpString out) {
  if (phase_ != Phase::Active) return;
  if (auto subject = subjects_.extract(token); subject) {
    const auto &[actor, body] = subject.mapped();
    if (game_.bodyRevision(actor) != body) {
      ++hub_.expired;
      return;
    }
  }
  Scope scope(*this);
  auto start = Hub::Clock::now();
  TpStatus status = TP_FAULT;
  try { status = fn(user, token, result, out); } catch (...) {}
  hub_.record(*this, start, status, "completion");
}

void Instance::extend() {
  api_.modify = [](void *ctx, uint64_t id, const TpEdit *edit) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (!edit) return TP_INVALID;
      if (s.phase_ != Phase::Active || !s.event_) return TP_WRONG_PHASE;
      if (!id || id != s.event_->action) return TP_STALE;
      if (!s.edits_ || !s.event_->editable || s.event_->readonly || s.event_->cancelled)
        return TP_DENIED;
      return s.edits_->stage(*edit);
    });
  };
  installGui(gui_, game_);
  api_.gui = &gui_;
  installInventory(inventory_, game_);
  api_.inventory = &inventory_;
  installEntity(entity_, game_);
  api_.entity = &entity_;
  installWorld(world_, game_);
  api_.world = &world_;
  installServer(server_, game_);
  api_.server = &server_;

  api_.submit = [](void *ctx, TpString in, TpWorkFn fn, TpDoneFn done, void *user, uint64_t *id) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.observing()) return TP_DENIED;
      if (s.phase_ != Phase::Active) return TP_WRONG_PHASE;
      const auto actor = s.event_ ? s.event_->actor : s.invocation_ ? s.sender_ : TpHandle{};
      const auto body = actor.host ? s.game_.bodyRevision(actor) : 0;
      if (actor.host && !body) return TP_STALE;
      auto result = s.hub_.worker.submit(s.generation_, in, fn, done, user, id);
      if (result == TP_OK && body) {
        try { s.subjects_.emplace(*id, std::pair{actor, body}); }
        catch (...) { s.hub_.worker.cancel(s.generation_, *id); throw; }
      }
      return result;
    });
  };
  api_.cancel_work = [](void *ctx, uint64_t token) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.observing()) return TP_DENIED;
      if (!s.hub_.worker.cancel(s.generation_, token)) return TP_STALE;
      s.subjects_.erase(token);
      return TP_OK;
    });
  };
  api_.provide = [](void *ctx, TpString name, uint32_t version, TpServiceFn fn, void *user) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.phase_ != Phase::Enabling) return TP_WRONG_PHASE;
      return s.hub_.services.add(s.generation_, name, version, fn, user);
    });
  };
  api_.find = [](void *ctx, TpString name, uint32_t version, uint64_t *proxy) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (!s.readable()) return TP_WRONG_PHASE;
      return s.hub_.services.find(s.generation_, name, version, proxy);
    });
  };
  api_.call = [](void *ctx, uint64_t proxy, TpString in, char *out, uint32_t *size) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.observing()) return TP_DENIED;
      if (s.phase_ != Phase::Active) return TP_WRONG_PHASE;
      return s.hub_.services.call(s.generation_, proxy, in, out, size);
    });
  };
  api_.listen = [](void *ctx, uint32_t kind, uint32_t version, uint32_t priority,
                   uint32_t flags, TpEventFn fn, void *user, uint64_t *token) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.phase_ != Phase::Enabling) return TP_WRONG_PHASE;
      const auto status = s.hub_.events.add(s.generation_, kind, version, priority,
                                            flags, fn, user, token);
      if (status != TP_OK) s.failedRegistration_ = true;
      else if (kind == TP_BREAK_BEFORE && priority != TP_MONITOR) s.protector_ = true;
      return status;
    });
  };
  api_.unlisten = [](void *ctx, uint64_t token) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.phase_ != Phase::Active) return TP_WRONG_PHASE;
      if (s.hub_.required.contains(s.id())) return TP_DENIED;
      return s.hub_.events.remove(s.generation_, token);
    });
  };
  api_.allowed = [](void *ctx, TpHandle actor, TpString key) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      const auto node = copyText(key, 128);
      if (!node.starts_with(s.id() + ".")) return TP_DENIED;
      return s.game_.allowed(actor, node);
    });
  };
  api_.reward = [](void *ctx, uint64_t action, TpString item, uint32_t count) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.observing()) return TP_DENIED;
      if (!s.event_ || s.event_->kind != TP_BREAK_AFTER || action != s.event_->action)
        return TP_WRONG_PHASE;
      if (copyText(item, 128) != "minecraft:apple") return TP_UNSUPPORTED;
      return s.hub_.reward(s.generation_, *s.event_, count);
    });
  };
  api_.get = [](void *ctx, TpString key, char *buffer, uint32_t *capacity) {
    return checked(ctx, [&](Instance &s) { return s.storage_.get(key, buffer, capacity); });
  };
  api_.put = [](void *ctx, TpString key, TpString value) {
    return checked(ctx, [&](Instance &s) -> TpStatus {
      if (s.observing()) return TP_DENIED;
      if (s.phase_ != Phase::Active || s.candidate_) return TP_WRONG_PHASE;
      return s.storage_.put(key, value);
    });
  };
  api_.config = [](void *ctx, TpString key, TpString fallback, char *buffer, uint32_t *capacity) {
    return checked(ctx, [&](Instance &s) { return s.storage_.config(key, fallback, buffer, capacity); });
  };
}
} // namespace tuff::plugin
