#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/server.h>
#include <fstream>
#include <limits>
#include <string>

#ifdef OTHER_PLUGIN
#define PLUGIN_ID "test.otherboss"
#define ROOT_NAME "otherboss"
#else
#define PLUGIN_ID "test.boss"
#define ROOT_NAME "bossprobe"
#endif

struct Probe final : tp::Plugin {
  TpStatus run(tp::Invocation call) {
    auto &s = *api().server;
    auto *ctx = api().context;
    auto me = call.actor();
    TpHandle bar{}, guest{};
    TpBossBar data{{"first", 5}, .25f, TP_BOSS_BLUE, TP_BOSS_NOTCHED_6, 0};
#define CHECK(expr) if (!(expr)) return call.reply("boss-fail " + std::to_string(__LINE__))
    if (call.args() == "stale") {
      CHECK(std::ifstream("boss.handle", std::ios::binary)
                .read(reinterpret_cast<char *>(&bar), sizeof bar));
      CHECK(s.boss_update(ctx, bar, &data) == TP_STALE);
      CHECK(s.boss_visible(ctx, bar, me, 1) == TP_STALE);
      CHECK(s.boss_delete(ctx, bar) == TP_STALE);
      return call.reply("stale-pass");
    }
    CHECK(s.find_player(ctx, {"DemoGuest", 9}, &guest) == TP_OK);
    auto invalid = data;
    invalid.progress = std::numeric_limits<float>::quiet_NaN();
    CHECK(s.boss_create(ctx, &invalid, &bar) == TP_INVALID);
    CHECK(s.boss_create(ctx, &data, &bar) == TP_OK);
    auto wrong = me;
    ++wrong.generation;
    CHECK(s.boss_visible(ctx, bar, wrong, 1) == TP_STALE);
    CHECK(s.boss_visible(ctx, bar, me, 2) == TP_INVALID);
    CHECK(s.boss_visible(ctx, bar, me, 1) == TP_OK);
    CHECK(s.boss_visible(ctx, bar, me, 1) == TP_OK);
    invalid = data;
    invalid.flags = 8;
    CHECK(s.boss_update(ctx, bar, &invalid) == TP_INVALID);
    data = {{"next", 4}, .75f, TP_BOSS_WHITE, TP_BOSS_NOTCHED_20, 7};
    CHECK(s.boss_update(ctx, bar, &data) == TP_OK);
    CHECK(s.boss_update(ctx, bar, &data) == TP_OK);
    CHECK(s.boss_visible(ctx, bar, guest, 1) == TP_OK);
    CHECK(s.boss_visible(ctx, bar, me, 0) == TP_OK);
    CHECK(s.boss_visible(ctx, bar, me, 0) == TP_OK);
    data.progress = 1;
    CHECK(s.boss_update(ctx, bar, &data) == TP_OK);
    CHECK(s.boss_delete(ctx, bar) == TP_OK);
    auto expired = bar;
    CHECK(s.boss_create(ctx, &data, &bar) == TP_OK);
    CHECK(s.boss_delete(ctx, expired) == TP_STALE);
    CHECK(s.boss_visible(ctx, bar, guest, 1) == TP_OK);
    CHECK(std::ofstream("boss.handle", std::ios::binary)
              .write(reinterpret_cast<const char *>(&bar), sizeof bar));
    TpPlayerInfo info{};
    CHECK(s.set_xp(ctx, me, 3, .5f, 32) == TP_OK);
    CHECK(s.set_xp(ctx, me, 3, 1, 33) == TP_INVALID);
    CHECK(s.player(ctx, me, &info) == TP_OK);
    CHECK(info.xp_progress == .5f && info.xp_level == 3 && info.xp_total == 32);
    return call.reply("boss-pass");
#undef CHECK
  }
  TpStatus onEnable() {
    if (!api().server || api().server->header.size < TP_END(TpServerApi, set_xp))
      return TP_UNSUPPORTED;
    return command({ROOT_NAME, ROOT_NAME, PLUGIN_ID ".run", TP_ARG_GREEDY, TP_DEFAULT_OP},
                   [this](tp::Invocation call) { return run(call); });
  }
};
TUFF_PLUGIN_ENTRY(Probe, PLUGIN_ID, "1.0.0")
