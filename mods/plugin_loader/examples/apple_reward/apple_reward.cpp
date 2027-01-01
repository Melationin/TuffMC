#include <tuff_plugin/plugin.hpp>

struct Apples final : tp::Plugin {
  static TpStatus grant(void *user, const TpEvent *event) {
    if (event->source != TP_PLAYER) return TP_OK;
    const auto &host = static_cast<Apples *>(user)->api();
    return host.reward(host.context, event->action, {"minecraft:apple", 15}, 1);
  }
  TpStatus onEnable() {
    uint64_t token{};
    return api().listen(api().context, TP_BREAK_AFTER, 1, TP_NORMAL, 0, grant, this, &token);
  }
};
TUFF_PLUGIN_ENTRY(Apples, "demo.apple_reward", "1.0.0")
