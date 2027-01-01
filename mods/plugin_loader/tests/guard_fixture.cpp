// Deliberately raw ABI: the throw mode tests the host exception boundary,
// without the C++ SDK translating exceptions to a status first.
#include <tuff_plugin/abi.h>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
constexpr std::string_view mode = GUARD_MODE;
static_assert(mode == "deny" || mode == "allow" || mode == "throw" || mode == "bad");
constexpr TpString str(std::string_view s) {
  return {s.data(), static_cast<uint32_t>(s.size())};
}

struct Guard {
  const TpHost *host;
  bool threw = false;
};

TpStatus TP_CALL before(void *user, const TpEvent *e) {
  if (!e || e->kind != TP_BREAK_BEFORE || e->version != 1 || e->readonly ||
      e->source != TP_PLAYER || !e->action || !e->actor.host || !e->block.size)
    return TP_FAULT;
  auto &guard = *static_cast<Guard *>(user);
  const bool fault = mode == "throw" && !guard.threw;
  std::printf("GUARD " GUARD_VERSION " %s %d %d %d action=%llu\n",
              fault ? "throw" : mode == "deny" ? "deny" : "allow",
              e->x, e->y, e->z, static_cast<unsigned long long>(e->action));
  std::fflush(stdout);
  if (fault) {
    guard.threw = true;
    throw std::runtime_error("test.guard injected mining exception");
  }
  // Even a second call to the faulting instance would now allow mining.
  return mode == "deny" ? TP_DENIED : TP_OK;
}

TpStatus TP_CALL create(const TpHost *host, void **out) {
  if (!host || host->header.size < TP_END(TpHost, listen) || !host->listen)
    return TP_UNSUPPORTED;
  *out = new Guard{host};
  return TP_OK;
}
TpStatus TP_CALL ok(void *) { return TP_OK; }
TpStatus TP_CALL enable(void *user) {
  auto &host = *static_cast<Guard *>(user)->host;
  uint64_t token = 0;
  const auto status = host.listen(host.context, TP_BREAK_BEFORE, 1, TP_NORMAL,
                                  0, before, user, &token);
  if (status != TP_OK)
    return status;
  if (mode == "bad") {
    std::puts("GUARD " GUARD_VERSION " fail-after-listen");
    std::fflush(stdout);
    return TP_FAULT;
  }
  return TP_OK;
}
void TP_CALL destroy(void *user) { delete static_cast<Guard *>(user); }
} // namespace

extern "C" TP_EXPORT TpStatus TP_CALL tuff_plugin_query_v1(
    const TpHeader *header, TpPlugin *out, uint32_t capacity) {
  if (!header || header->major != TP_ABI_MAJOR || header->minor < 1)
    return TP_UNSUPPORTED;
  if (!out || capacity < sizeof(TpPlugin))
    return TP_SHORT;
  *out = {{TP_ABI_MAJOR, 1, sizeof(TpPlugin)}, str("test.guard"),
          str(GUARD_VERSION), create, ok, enable, ok, destroy};
  return TP_OK;
}
