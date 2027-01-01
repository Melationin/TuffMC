// Compiled and loaded by vital.py, not a standalone executable.
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/inventory.h>
#include <tuff_plugin/world.h>
#include <algorithm>
#include <string_view>

template<size_t N> constexpr TpString s(const char (&x)[N]) { return {x,N-1}; }
static std::string_view view(TpString x) { return {x.data ? x.data : "", x.size}; }

class Vital final : public tp::Plugin {
  TpEntitySnapshot subject{};
  uint64_t pending{};
  unsigned heals{}, burns{}, saves{}, deaths{}, completed{};
  bool failed{};

  TpStatus observe(const TpEvent &e) {
    if (!subject.entity.host) return TP_OK;
    if (!std::equal(subject.uuid, subject.uuid + 4, e.uuid) ||
        view(e.data) != subject.type || !e.action) failed = true;
    if (e.kind == TP_DEATH) {
      ++deaths;
      if (e.phase != TP_AFTER || !e.readonly || saves != 2) failed = true;
      return TP_OK;
    }
    const auto &h = api();
    TpEdit patch{};
    patch.fields = TP_EDIT_VALUE;
    auto edit = [&](double value) {
      patch.value = value;
      return h.modify(h.context, e.action, &patch);
    };
    if (e.phase == TP_AFTER) {
      if (!e.readonly || e.editable || e.action != pending || edit(1) != TP_DENIED)
        failed = true;
      pending = 0;
      ++completed;
      const bool noop = e.kind == TP_COMBUST && burns == 3;
      if (e.result != (noop ? TP_DENIED : TP_OK)) failed = true;
      return TP_OK;
    }
    if (pending || e.readonly ||
        e.editable != (e.kind == TP_RESURRECT ? 0u : unsigned(TP_EDIT_VALUE)))
      failed = true;
    // Direct entity setters stay forbidden even during editable decisions.
    if (h.entity->ignite(h.context, subject.entity, 0) != TP_DENIED) failed = true;
    if (e.kind == TP_RESURRECT) {
      if (view(e.text) != "generic" || e.flags != (saves ? 0u : 1u)) failed = true;
      if (++saves == 2) return TP_DENIED;
    } else if (e.kind == TP_HEAL) {
      if (e.value != 1 || edit(-1) != TP_INVALID) failed = true;
      if (++heals == 1) return TP_DENIED;
      if (edit(heals == 2 ? 2.5 : 100) != TP_OK) failed = true;
    } else {
      if (e.value != 80 || edit(32768) != TP_INVALID) failed = true;
      if (++burns == 1) return TP_DENIED;
      if (edit(burns == 2 ? 37 : 10) != TP_OK) failed = true;
    }
    pending = e.action;
    return TP_OK;
  }

  TpStatus run(tp::Invocation call) {
    const auto &h = api();
    auto ctx = h.context;
    auto &e = *h.entity;
    auto &inv = *h.inventory;
    TpHandle world{}, pig{}, guest{};
    TpEntityDamage hit{};
    TpEntitySnapshot state{};
#define CHECK(x) do { if (!(x)) return call.reply("vital-failed " #x); } while(false)
    CHECK(h.world->at(ctx, 0, &world) == TP_OK);
    CHECK(e.summon(ctx, world, s("pig"), {6,64,7}, &pig) == TP_OK);
    CHECK(e.damage(ctx, pig, TP_DAMAGE_GENERIC, 4, {}, &hit) == TP_OK && hit.accepted);
    CHECK(e.get(ctx, pig, &subject) == TP_OK);
    CHECK(e.heal(ctx, pig, 1) == TP_OK && heals == 1 && !completed);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.health == subject.health);
    CHECK(e.heal(ctx, pig, 1) == TP_OK && completed == 1);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.health == subject.health + 2.5f);
    CHECK(e.heal(ctx, pig, 1) == TP_OK && completed == 2);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.health == state.max_health);
    CHECK(e.set_base(ctx, pig, s("burning_time"), 0.5) == TP_OK);
    CHECK(e.ignite(ctx, pig, 160) == TP_OK && burns == 1 && completed == 2);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.fire_ticks == subject.fire_ticks);
    CHECK(e.ignite(ctx, pig, 160) == TP_OK && completed == 3);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.fire_ticks == 37);
    CHECK(e.ignite(ctx, pig, 160) == TP_OK && completed == 4);
    CHECK(e.ignite(ctx, pig, 20) == TP_OK && burns == 3);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.fire_ticks == 37);
    CHECK(e.ignite(ctx, pig, 0) == TP_OK && burns == 3);
    CHECK(e.get(ctx, pig, &state) == TP_OK && state.fire_ticks == 0 && !failed);
    subject = {};
    CHECK(e.remove(ctx, pig) == TP_OK);
    CHECK(h.players(ctx, [](void *out, const TpPlayer *p) -> TpStatus {
      if (view(p->name) == "DemoGuest") *static_cast<TpHandle *>(out) = p->player;
      return TP_OK;
    }, &guest) == TP_OK && guest.host);
    CHECK(e.get(ctx, guest, &subject) == TP_OK);
    TpInventoryView v{};
    TpItemStack empty{}, totem{s("minecraft:totem_of_undying"), {}, 1, 0};
    auto equip = [&](unsigned slot) {
      return inv.view(ctx, guest, &v) == TP_OK &&
             inv.replace(ctx, &v, TP_INV_PLAYER, slot, &empty, &totem) == TP_OK;
    };
    auto has = [&](unsigned slot, unsigned count) {
      TpItemStack stack{};
      char buf[512];
      uint32_t n = sizeof buf;
      return inv.view(ctx, guest, &v) == TP_OK &&
             inv.read(ctx, &v, TP_INV_PLAYER, slot, &stack, buf, &n) == TP_OK &&
             stack.count == count && (!count || view(stack.id) == view(totem.id));
    };
    CHECK(equip(40));
    CHECK(e.damage(ctx, guest, TP_DAMAGE_GENERIC, 100, {}, &hit) == TP_OK);
    CHECK(hit.accepted && !hit.dead && hit.health_after == 1 && has(40, 0));
    TpEffect effect{};
    CHECK(e.effect(ctx, guest, s("regeneration"), &effect) == TP_OK && effect.ticks == 900);
    CHECK(saves == 1 && completed == 5 && heals == 3 && !deaths && !failed);
    // Higher second hit penetrates hurt cooldown. Both hands must survive
    // a single veto. keep_inventory isolates consumption from death drops.
    CHECK(equip(40));
    const auto main = v.selected;
    CHECK(equip(main));
    CHECK(e.damage(ctx, guest, TP_DAMAGE_GENERIC, 1000, {}, &hit) == TP_OK);
    CHECK(hit.accepted && hit.dead && hit.health_after == 0 && deaths == 1);
    CHECK(has(main, 1) && has(40, 1));
    CHECK(saves == 2 && completed == 5 && heals == 3 && !pending && !failed);
    return call.reply("vital-pass");
#undef CHECK
  }
public:
  TpStatus onEnable() {
    for (auto kind : {TP_HEAL, TP_RESURRECT, TP_COMBUST, TP_DEATH}) {
      auto rc = listen(kind, [this](const auto &e){ return observe(e); });
      if (rc != TP_OK) return rc;
    }
    return command({"vitalprobe","vitalprobe","test.vital.run",TP_ARG_NONE,TP_DEFAULT_OP},
                   [this](auto c){ return run(c); });
  }
};
TUFF_PLUGIN_ENTRY(Vital, "test.vital", "1.0.0")
