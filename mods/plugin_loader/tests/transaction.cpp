// Loaded by transactions.py. All five modes use the same versioned ABI.
#include <tuff_plugin/abi.h>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <cstdio>
#include <string_view>
#include <thread>

namespace {
constexpr TpString str(std::string_view s) {
  return {s.data(), static_cast<uint32_t>(s.size())};
}
constexpr auto id = "test." MODE;
TpHost api{}, prior{};
TpInvocation previous{};
TpHandle guest{}, body{}, world{};
bool nether = false;
bool departed = false;
int generation;
void record(const char *what) {
  std::printf("FIXTURE %s %s\n", id, what);
  std::fflush(stdout);
}
TpStatus create(const TpHost *host, void **out) {
  record("create");
  if (std::string_view(MODE) == "create")
    return TP_FAULT;
  prior = api;
  api = *host;
  *out = &api;
  ++generation;
  return TP_OK;
}
TpStatus load(void *) {
  record("load");
  return std::string_view(MODE) == "load" ? TP_FAULT : TP_OK;
}
TpStatus checkPlayer(void *context, const TpPlayer *player) {
  if (player->uuid.size != 36 || !player->dimension.size ||
      !player->player.host || player->entity.kind == player->player.kind)
    return TP_FAULT;
  bool justTeleported = false;
  if (std::string_view(player->name.data, player->name.size) == "DemoGuest") {
    if (departed && api.message(api.context, guest, str("forbidden")) != TP_STALE)
      return TP_FAULT;
    const bool changed = std::string_view(player->dimension.data, player->dimension.size)
                         == "minecraft:the_nether";
    if (!departed && guest.host && nether != changed) {
      if (guest.slot != player->player.slot || guest.generation != player->player.generation ||
          body.generation == player->entity.generation || world.slot == player->world.slot)
        return TP_FAULT;
      justTeleported = true;
      record(changed ? "nether" : "overworld");
    }
    nether = changed;
    departed = false;
    guest = player->player;
    body = player->entity;
    world = player->world;
  }
  auto &n = *static_cast<int *>(context);
  ++n;
  uint32_t size = 0;
  const int x = std::floor(player->x), z = std::floor(player->z);
  const auto handle = player->world;
  const auto result = api.block(api.context, handle, x, 0, z, nullptr, &size);
  // Teleport can precede installation of the destination chunk while frozen.
  if (justTeleported && result == TP_NOT_LOADED) {
    record("destination-not-loaded");
    return TP_OK;
  }
  if (result != TP_SHORT || size == 0 || size > 512)
    return TP_FAULT;
  char buf[512];
  if (api.block(api.context, handle, x, 0, z, buf, &size) != TP_OK ||
      !std::string_view(buf, size).starts_with("minecraft:") ||
      api.block(api.context, handle, 19000000, 1, 19000000, buf, &size) != TP_NOT_LOADED)
    return TP_FAULT;
  auto stale = handle;
  ++stale.host;
  if (api.block(api.context, stale, 0, 0, 0, buf, &size) != TP_STALE ||
      api.message(api.context, player->entity, str("forbidden")) != TP_STALE)
    return TP_FAULT;
  return TP_OK;
}
TpStatus invoke(void *, const TpInvocation *call) {
  if (call->args.size) {
    uint64_t token;
    auto result = api.submit(api.context, {},
        [](void *, TpString, char *, uint32_t *size, int (*cancelled)(void *), void *ctx) -> TpStatus {
          using namespace std::chrono_literals;
          auto until = std::chrono::steady_clock::now() + 10s;
          while (!std::filesystem::exists("resume.job")) {
            if (cancelled(ctx) || std::chrono::steady_clock::now() > until) return TP_FAULT;
            std::this_thread::sleep_for(2ms);
          }
          *size = 0;
          return TP_OK;
        },
        [](void *, uint64_t, TpStatus, TpString) -> TpStatus {
          record("unexpected-delivery");
          return TP_FAULT;
        }, nullptr, &token);
    return call->reply(call->context, str(result == TP_OK ? "waiting" : "job failed"));
  }
  int count = 0;
  bool ok = api.players(api.context, checkPlayer, &count) == TP_OK;
  if (ok && count == 1 && guest.host) {
    departed = api.message(api.context, guest, str("forbidden")) == TP_STALE;
    return call->reply(call->context, str(departed ? "departed" : "bad handle"));
  }
  ok &= count == 2;
  if (previous.reply)
    ok &= previous.reply(previous.context, str("stale")) == TP_STALE;
  previous = *call;
  return call->reply(call->context, str(ok ? "checked" : "bad snapshot"));
}
TpStatus enable(void *) {
  record("enable");
  TpStatus result = TP_OK;
  std::thread([&] { result = api.log(api.context, str("wrong thread")); }).join();
  if (result != TP_WRONG_THREAD ||
      (generation > 1 && prior.log(prior.context, str("wrong generation")) != TP_STALE) ||
      api.message(api.context, {}, str("too early")) != TP_WRONG_PHASE)
    return TP_FAULT;
  uint64_t task;
  if (api.schedule(api.context, 0, 1, [](void *) -> TpStatus {
        record("task");
        uint64_t next;
        return api.schedule(api.context, 0, 0, [](void *) -> TpStatus {
          record("next"); return TP_OK;
        }, nullptr, &next);
      }, nullptr, &task) != TP_OK)
    return TP_FAULT;
  TpCommand cmd{str("inspect"), str("inspect"), str("test." MODE ".inspect"),
                TP_ARG_GREEDY, TP_DEFAULT_OP, invoke, nullptr};
  if (api.command(api.context, &cmd) != TP_OK)
    return TP_FAULT;
  if (std::string_view(MODE) == "conflict") {
    cmd.name = str("shadow");
    cmd.alias = str("tick");
    return api.command(api.context, &cmd);
  }
  return std::string_view(MODE) == "enable" ? TP_FAULT : TP_OK;
}
TpStatus disable(void *) { record("disable"); return TP_OK; }
void destroy(void *) { record("destroy"); }
} // namespace
extern "C" TpStatus tuff_plugin_query_v1(const TpHeader *, TpPlugin *out, uint32_t capacity) {
  if (capacity < sizeof(TpPlugin))
    return TP_SHORT;
  *out = {{1, TP_ABI_MINOR, sizeof(TpPlugin)}, str(id), str("1.0.0"), create, load, enable, disable, destroy};
  return TP_OK;
}
