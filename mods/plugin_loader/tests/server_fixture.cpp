// Disposable two-client fixture for server.py. Never install on a production
// server.
#include <algorithm>
#include <limits>
#include <string>
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/server.h>
#include <vector>

namespace {
template <size_t N> constexpr TpString str(const char (&s)[N]) {
  return {s, N - 1};
}
bool same(TpHandle a, TpHandle b) {
  return a.host == b.host && a.slot == b.slot && a.generation == b.generation &&
         a.kind == b.kind;
}
class Probe final : public tp::Plugin {
  TpStatus run(tp::Invocation call) {
    const auto &apiServer = *api().server;
    auto *ctx = api().context;
    auto me = call.actor();
    TpServerInfo info{};
    TpPlayerInfo before{}, after{};
    TpHandle guest{}, found{};
#define VERIFY(expr)                                                           \
  do {                                                                         \
    if (!(expr))                                                               \
      return call.reply("server-fail " + std::to_string(__LINE__) +            \
                        " " #expr);                                            \
  } while (false)
    VERIFY(apiServer.info(ctx, &info) == TP_OK && info.protocol == 775 &&
           info.online == 2 && info.worlds);
    VERIFY(apiServer.find_player(ctx, str("DemoGuest"), &guest) == TP_OK);
    VERIFY(apiServer.find_player(ctx, str("DemoAdmin"), &found) == TP_OK &&
           same(me, found));
    VERIFY(apiServer.find_player(ctx, str("absent"), &found) == TP_NOT_LOADED);
    if (call.args() == "kick") {
      VERIFY(apiServer.kick(ctx, guest, str("server-kick")) == TP_OK);
      VERIFY(apiServer.player(ctx, guest, &after) == TP_STALE);
      return call.reply("server-kicked");
    }
    uint32_t count = 0;
    VERIFY(apiServer.online(ctx, nullptr, &count) == TP_SHORT && count == 2);
    std::vector<TpHandle> all(count);
    count = 1;
    VERIFY(apiServer.online(ctx, all.data(), &count) == TP_SHORT &&
           count == 2 && !all.front().kind);
    VERIFY(apiServer.online(ctx, all.data(), &count) == TP_OK);
    VERIFY(std::ranges::any_of(all, [&](TpHandle h) { return same(h, me); }));
    VERIFY(
        std::ranges::any_of(all, [&](TpHandle h) { return same(h, guest); }));
    VERIFY(apiServer.player(ctx, me, &before) == TP_OK && before.alive);
    VERIFY(apiServer.player(ctx, before.world, &after) == TP_STALE);
    auto stale = me;
    ++stale.generation;
    VERIFY(apiServer.set_mode(ctx, stale, 0) == TP_STALE);
    VERIFY(apiServer.set_mode(ctx, me, 4) == TP_INVALID);
    VERIFY(apiServer.set_food(ctx, me, 10, 11, 0) == TP_INVALID);
    VERIFY(apiServer.set_food(ctx, me, 10,
                              std::numeric_limits<float>::quiet_NaN(),
                              0) == TP_INVALID);
    VERIFY(apiServer.give_xp(ctx, me, 100001) == TP_INVALID);
    VERIFY(apiServer.set_command_level(ctx, me, 5) == TP_INVALID);
    VERIFY(apiServer.set_command_level(ctx, me, before.permission_level) ==
           TP_OK);
    VERIFY(apiServer.set_mode(ctx, me, 0) == TP_OK);
    VERIFY(apiServer.set_food(ctx, me, 16, 3.5f, 1) == TP_OK);
    VERIFY(apiServer.give_levels(ctx, me, 1) == TP_OK);
    VERIFY(apiServer.give_xp(ctx, me, 2) == TP_OK);
    VERIFY(apiServer.player(ctx, me, &after) == TP_OK && after.game_mode == 0 &&
           after.food == 16 && after.saturation == 3.5f &&
           after.exhaustion == 1 && after.xp_total == before.xp_total + 2 &&
           after.xp_level == before.xp_level + 1);
    VERIFY(apiServer.set_mode(ctx, me, before.game_mode) == TP_OK);
    TpStyledText style{str("server-styled"), 0x12ab34, TP_TEXT_BOLD};
    VERIFY(apiServer.component(ctx, me, &style, 0) == TP_OK);
    VERIFY(apiServer.title(ctx, me, TP_TITLE_TIMES, {}, 2, 10, 3) == TP_OK);
    VERIFY(apiServer.title(ctx, me, TP_TITLE_SUBTITLE, str("server-sub"), 0, 0,
                           0) == TP_OK);
    VERIFY(apiServer.title(ctx, me, TP_TITLE_TEXT, str("server-title"), 0, 0,
                           0) == TP_OK);
    VERIFY(apiServer.title(ctx, me, TP_TITLE_ACTION_BAR, str("server-bar"), 0,
                           0, 0) == TP_OK);
    VERIFY(apiServer.tab_list(ctx, me, str("server-header"),
                              str("server-footer")) == TP_OK);
    VERIFY(apiServer.tab_name(ctx, me, guest, str("server-alias")) == TP_OK);
    VERIFY(apiServer.tab_name(ctx, me, guest, {}) == TP_OK);
    VERIFY(apiServer.show_cooldown(ctx, me, str("minecraft:ender_pearl"), 20) ==
           TP_OK);
    TpSound sound{str("minecraft:block.note_block.pling"),
                  0,
                  0,
                  0,
                  17,
                  1,
                  1,
                  TP_SOUND_MASTER};
    bool located = false;
    VERIFY(players([&](const TpPlayer &p) {
             if (same(p.player, me)) {
               sound.x = p.x;
               sound.y = p.y;
               sound.z = p.z;
               located = true;
             }
             return TP_OK;
           }) == TP_OK &&
           located);
    VERIFY(apiServer.sound(ctx, me, &sound) == TP_OK);
    VERIFY(apiServer.stop_sound(ctx, me, sound.id, TP_SOUND_MASTER) == TP_OK);
    TpParticle particle{
        str("minecraft:flame"), sound.x, sound.y, sound.z, 0, 0, 0, 0, 3, 0, 0};
    VERIFY(apiServer.particle(ctx, me, &particle) == TP_OK);
    particle.options = str("minecraft:missing");
    VERIFY(apiServer.particle(ctx, me, &particle) == TP_INVALID);
    constexpr uint8_t data[] = {0, 42, 0, 255};
    auto channel = str("test.server:probe");
    VERIFY(apiServer.payload(ctx, me, str("minecraft:brand"), data,
                             sizeof data) == TP_DENIED);
    VERIFY(apiServer.payload(ctx, me, channel, nullptr, 4) == TP_INVALID);
    VERIFY(apiServer.payload(ctx, me, channel, data, 32768) == TP_INVALID);
    VERIFY(apiServer.payload(ctx, me, channel, data, sizeof data) == TP_OK);
    VERIFY(apiServer.broadcast(ctx, str("server-all"), &count) == TP_OK &&
           count == 2);
    return call.reply("server-pass");
#undef VERIFY
  }

public:
  TpStatus onEnable() {
    if (!api().server ||
        api().server->header.size < TP_END(TpServerApi, show_cooldown) ||
        api().server->header.major != TP_ABI_MAJOR)
      return TP_UNSUPPORTED;
    return command({"serverprobe", "serverprobe", "test.server.run",
                    TP_ARG_GREEDY, TP_DEFAULT_OP},
                   [this](tp::Invocation call) { return run(call); });
  }
};
} // namespace
TUFF_PLUGIN_ENTRY(Probe, "test.server", "1.0.0")
