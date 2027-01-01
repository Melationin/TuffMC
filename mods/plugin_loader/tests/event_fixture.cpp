#include <tuff_plugin/plugin.hpp>
#include <fstream>
#include <string_view>

namespace {
// The test runs each server in its own cwd. Flush before returning so TCP
// fences can delimit the callbacks without relying on console buffering.
struct Fixture final : tp::Plugin {
  std::ofstream trace{"events.tsv"};

  static std::string_view text(TpString s) {
    return s.size ? std::string_view(s.data, s.size) : std::string_view{};
  }

  static TpStatus TP_CALL record(void *user, const TpEvent *e) noexcept {
    auto &fixture = *static_cast<Fixture *>(user);
    auto &out = fixture.trace;
    if (e->kind == TP_BREAK_AFTER &&
        (e->priority != TP_MONITOR ||
         fixture.api().reward(fixture.api().context, e->action, {"minecraft:apple",15}, 1) != TP_DENIED))
      return TP_FAULT;
    const auto &a = e->actor;
    out << e->kind << '\t' << e->version << '\t' << e->source << '\t'
        << e->cancelled << '\t' << e->readonly << '\t' << e->action << '\t'
        << a.host << ':' << a.generation << ':' << a.kind << ':' << a.slot << '\t'
        << e->x << '\t' << e->y << '\t' << e->z << '\t'
        << e->inserted << '\t' << e->overflow << '\t' << e->result << '\t'
        << text(e->dimension) << '\t' << text(e->block) << std::endl;
    if (!out) return TP_FAULT;
    // Only the low-priority callback decides. MONITOR records the final veto.
    if (e->kind == TP_BREAK_BEFORE && !e->readonly &&
        e->x == 1 && e->y == 64 && e->z == 1)
      return TP_DENIED;
    return TP_OK;
  }

  TpStatus onEnable() {
    if (!trace || !api().listen) return TP_FAULT;
    uint64_t token{};
    for (auto kind : {TP_JOIN, TP_LEAVE, TP_BREAK_BEFORE, TP_BREAK_AFTER, TP_REWARD_RESULT}) {
      auto status = api().listen(api().context, kind, 1, TP_MONITOR, 0, record, this, &token);
      if (status != TP_OK) return status;
    }
    return api().listen(api().context, TP_BREAK_BEFORE, 1, TP_LOW, 0, record, this, &token);
  }
};
} // namespace

TUFF_PLUGIN_ENTRY(Fixture, "test.events", "1.0.0")
