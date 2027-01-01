// Native fault injection for ops.py only. Deliberately throws and aborts on request.
#include <tuff_plugin/abi.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>

namespace {
using namespace std::chrono_literals;
using namespace std::literals::string_view_literals;
constexpr auto id = "test." ROLE;
constexpr auto role = ROLE ""sv;
constexpr auto version = VERSION ""sv;
constexpr TpString text(std::string_view s) {
  return {s.data(), static_cast<uint32_t>(s.size())};
}
constexpr auto service = text("test.source.echo");
constexpr auto payload = "copy\0me"sv;

void mark(const char *what, uint64_t value = 0) {
  std::printf("OPS %s %s %s %llu\n", id, VERSION, what, static_cast<unsigned long long>(value));
  std::fflush(stdout);
}
TpStatus fail() {
  mark("FAIL");
  return TP_FAULT;
}

struct State {
  TpHost api;
  std::thread::id main = std::this_thread::get_id();
  uint64_t proxy = 0, lost = 0, job = 0, holds[16]{};
  std::atomic<bool> copied{false};
};

TpStatus provide(void *user, TpString input, char *out, uint32_t *size) {
  auto &s = *static_cast<State *>(user);
  if (std::string_view(input.data, input.size) != "ping" ||
      s.api.log(s.api.context, text("service provider context")) != TP_OK)
    return fail();
  auto space = *size;
  *size = version.size();
  if (!out || space < *size)
    return TP_SHORT;
  std::memcpy(out, version.data(), *size);
  return TP_OK;
}

TpStatus onLost(void *user, const TpEvent *event) {
  auto &s = *static_cast<State *>(user);
  if (event->kind != TP_SERVICE_LOST || !event->readonly || !s.proxy ||
      event->action != s.proxy || s.lost == s.proxy)
    return fail();
  s.lost = event->action;
  mark("lost", s.lost);
  return TP_OK;
}

TpStatus echo(void *user, TpString input, char *out, uint32_t *size, int (*)(void *), void *) {
  auto &s = *static_cast<State *>(user);
  while (!s.copied.load())
    std::this_thread::yield();
  uint32_t length = 0;
  if (std::this_thread::get_id() == s.main ||
      s.api.block(s.api.context, {}, 0, 0, 0, nullptr, &length) != TP_WRONG_THREAD ||
      std::string_view(input.data, input.size) != payload || *size < input.size)
    return fail();
  *size = input.size;
  std::memcpy(out, input.data, *size);
  return TP_OK;
}

TpStatus done(void *user, uint64_t token, TpStatus result, TpString out) {
  auto &s = *static_cast<State *>(user);
  if (std::this_thread::get_id() != s.main || !token || token != s.job || result != TP_OK ||
      std::string_view(out.data, out.size) != payload ||
      s.api.log(s.api.context, text("completion context")) != TP_OK)
    return fail();
  s.job = 0;
  mark("done", token);
  return TP_OK;
}

TpStatus hold(void *, TpString, char *, uint32_t *size, int (*cancelled)(void *), void *ctx) {
  mark("running");
  auto deadline = std::chrono::steady_clock::now() + 30s;
  while (!cancelled(ctx)) {
    if (std::chrono::steady_clock::now() > deadline)
      return fail();
    std::this_thread::sleep_for(1ms);
  }
  mark("cancelled");
  // A file gate keeps this lease live until the supervisor has seen the
  // timeout AND a response from the host. Never wait indefinitely on a bug.
  if (role == "timeout") {
    while (true) {
      if (auto *file = std::fopen("ops.release", "r")) {
        std::fclose(file);
        break;
      }
      if (std::chrono::steady_clock::now() > deadline)
        return fail();
      std::this_thread::sleep_for(2ms);
    }
  }
  *size = 0;
  mark("returned");
  return TP_OK;
}

TpStatus forbidden(void *, uint64_t, TpStatus, TpString) { return fail(); }

TpStatus command(void *user, const TpInvocation *call) {
  auto &s = *static_cast<State *>(user);
  const auto &api = s.api;
  const auto ctx = api.context;
  const std::string_view arg(call->args.data, call->args.size);
  if (arg == "crash" && role == "crash") {
    mark("abort");
    std::abort();
  }
  if (arg == "throw") {
    mark("throw");
    throw 42; // Intentional violation of the plugin ABI to exercise the host guard.
  }
  if (arg == "slow") {
    std::this_thread::sleep_for(80ms);
    mark("slow");
  } else if (arg == "echo") {
    char bytes[] = "copy\0me";
    s.copied = false;
    auto status = api.submit(ctx, {bytes, sizeof(bytes) - 1}, echo, done, &s, &s.job);
    bytes[0] = 'X';
    s.copied = true;
    if (status != TP_OK || !s.job)
      return fail();
    mark("submitted", s.job);
  } else if (arg == "fill" || arg == "hold") {
    const size_t count = arg == "fill" ? 16 : 1;
    for (size_t i = 0; i < count; ++i)
      if (api.submit(ctx, {}, hold, forbidden, &s, &s.holds[i]) != TP_OK ||
          !s.holds[i] || (i && s.holds[i] <= s.holds[i - 1]))
        return fail();
    uint64_t extra = 0;
    if (count == 16 && api.submit(ctx, {}, hold, forbidden, &s, &extra) != TP_BUSY)
      return fail();
    mark("accepted", count);
  } else if (arg == "cancel") {
    // Cancel queued jobs first while the running job still owns the worker.
    for (size_t i = 16; i; --i)
      if (api.cancel_work(ctx, s.holds[i - 1]) != TP_OK ||
          api.cancel_work(ctx, s.holds[i - 1]) == TP_OK)
        return fail();
    mark("revoked");
  } else if (arg == "find") {
    uint64_t proxy = 0;
    if (api.find(ctx, service, 2, &proxy) != TP_UNSUPPORTED ||
        api.find(ctx, service, 1, &proxy) != TP_OK || !proxy || proxy == s.lost)
      return fail();
    s.proxy = proxy;
    mark("proxy", proxy);
  } else if (arg == "missing") {
    uint64_t proxy = 0;
    if (api.find(ctx, service, 1, &proxy) != TP_NOT_LOADED)
      return fail();
    mark("missing");
  } else if (arg == "stale" || arg == "call") {
    uint32_t size = 0;
    auto result = api.call(ctx, s.proxy, text("ping"), nullptr, &size);
    if (arg == "stale") {
      if (result != TP_STALE || !s.proxy || s.lost != s.proxy)
        return fail();
      mark("stale", s.proxy);
    } else {
      char data[64];
      if (result != TP_SHORT || !size || size > sizeof(data))
        return fail();
      auto required = size;
      if (api.call(ctx, s.proxy, text("ping"), data, &size) != TP_OK || size != required)
        return fail();
      return call->reply(call->context, {data, size});
    }
  } else if (arg == "version") {
    return call->reply(call->context, text(version));
  } else {
    return fail();
  }
  return TP_OK;
}

TpStatus create(const TpHost *host, void **out) {
  if (host->header.size < TP_END(TpHost, call) || !host->submit || !host->cancel_work ||
      !host->provide || !host->find || !host->call || !host->listen || !host->command ||
      !host->log || !host->block)
    return TP_UNSUPPORTED;
  *out = new State{*host};
  return TP_OK;
}
TpStatus load(void *) { return TP_OK; }
TpStatus enable(void *user) {
  auto &api = static_cast<State *>(user)->api;
  TpCommand cmd{text("ops" ROLE), text("ops" ROLE), text("test." ROLE ".ops"),
                TP_ARG_WORD, TP_DEFAULT_OP, command, user};
  if (api.command(api.context, &cmd) != TP_OK)
    return fail();
  if (role == "source" && api.provide(api.context, service, 1, provide, user) != TP_OK)
    return fail();
  uint64_t token = 0;
  if (role == "client" && api.listen(api.context, TP_SERVICE_LOST, 1, TP_NORMAL, 0,
                                     onLost, user, &token) != TP_OK)
    return fail();
  if (version == "1.1.0") {
    mark("reject");
    return TP_FAULT;
  }
  mark("enabled");
  return TP_OK;
}
TpStatus disable(void *) { mark("disable"); return TP_OK; }
void destroy(void *user) {
  mark("destroy");
  delete static_cast<State *>(user);
}
} // namespace

extern "C" TpStatus tuff_plugin_query_v1(const TpHeader *host, TpPlugin *out, uint32_t capacity) {
  if (!host || host->major != TP_ABI_MAJOR || host->minor < TP_ABI_MINOR)
    return TP_UNSUPPORTED;
  if (!out || capacity < sizeof(TpPlugin))
    return TP_SHORT;
  *out = {{TP_ABI_MAJOR, TP_ABI_MINOR, sizeof(TpPlugin)}, text(id), text(version),
          create, load, enable, disable, destroy};
  return TP_OK;
}
