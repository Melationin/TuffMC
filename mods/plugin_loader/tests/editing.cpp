// Loaded by editing.py. Observe the same operation at three priorities.
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/world.h>
#include <cmath>
#include <string>

template<size_t N> constexpr TpString s(const char (&x)[N]) { return {x,N-1}; }
class Editor : public tp::Plugin {
  unsigned rejected{}, seen{}, completed{}, watches{};
  bool failed{};
  TpStatus inspect(const TpEvent &event) {
    const auto &host = api();
    auto change = [&](const TpEdit &edit) {
      return host.modify(host.context, event.action, &edit);
    };
    TpEdit edit{};
    if (event.kind == TP_SPAWN_BEFORE) {
      if (event.phase != TP_BEFORE || std::string_view(event.data.data,event.data.size) != "plugin")
        return TP_OK;
      edit.fields = TP_EDIT_DESTINATION;
      edit.destination[0] = 7;
      edit.destination[1] = 64;
      edit.destination[2] = 8;
      if (event.editable != edit.fields || change(edit) != TP_OK) failed = true;
      return TP_OK;
    }
    if (event.kind != TP_DAMAGE || std::string_view(event.data.data,event.data.size) != "minecraft:pig")
      return TP_OK;
    edit.fields = TP_EDIT_VALUE;
    edit.value = 3;
    if (event.readonly || event.cancelled) {
      if (event.editable || change(edit)!=TP_DENIED) failed = true;
      if (event.priority == TP_MONITOR) {
        if (event.phase == TP_AFTER) ++completed;
        else if (event.cancelled && event.value == 5) ++rejected;
        else if (!event.cancelled && event.value == 4) ++watches;
        else failed = true;
      }
      return TP_OK;
    }
    if (event.editable != TP_EDIT_VALUE ||
        host.modify(host.context, event.action+1, &edit)!=TP_STALE)
      failed = true;
    if (event.priority == TP_LOW) {
      if (change(edit)!=TP_OK) failed = true;
      edit.value = NAN;
      if (change(edit)!=TP_INVALID) failed = true;
      edit.value = -1;
      if (change(edit)!=TP_INVALID) failed = true;
      edit.fields |= TP_EDIT_FLAGS;
      edit.value = 8;
      if (change(edit)!=TP_DENIED) failed = true;
      // A veto discards this listener's pending change.
      return event.value == 5 ? TP_DENIED : TP_OK;
    }
    if (event.value != 3) failed = true;
    ++seen;
    edit.value = 4;
    return change(edit);
  }
  TpStatus run(tp::Invocation call) {
    const auto &host = api();
    auto &e = *host.entity;
    auto ctx = host.context;
    TpHandle w{}, h{};
    TpEdit patch{};
    TpEntitySnapshot pig{};
    TpEntityDamage result{};
#define CHECK(x) do { if (!(x)) return call.reply("edit-failed " #x); } while(false)
    CHECK(host.modify(ctx,1,&patch)==TP_WRONG_PHASE);
    CHECK(host.world->at(ctx,0,&w)==TP_OK);
    CHECK(e.summon(ctx,w,s("pig"),{6,64,7},&h)==TP_OK);
    CHECK(e.get(ctx,h,&pig)==TP_OK && pig.position.x==7 && pig.position.z==8);
    const float hp = pig.health;
    CHECK(e.damage(ctx,h,TP_DAMAGE_GENERIC,5,{},&result)==TP_OK);
    CHECK(!result.accepted && rejected==1 && seen==0 && !failed);
    CHECK(e.get(ctx,h,&pig)==TP_OK && pig.health==hp);
    CHECK(e.damage(ctx,h,TP_DAMAGE_GENERIC,2,{},&result)==TP_OK);
    CHECK(result.accepted && result.health_after==hp-4);
    CHECK(e.get(ctx,h,&pig)==TP_OK && pig.health==hp-4);
    CHECK(seen==1 && completed==1 && watches==1 && !failed);
    CHECK(e.remove(ctx,h)==TP_OK);
    return call.reply("edit-pass");
  }
public:
  TpStatus onEnable() {
    for (auto priority : {TP_LOW,TP_HIGH,TP_MONITOR}) {
      auto rc = listen(TP_DAMAGE,[this](const auto &e){ return inspect(e); },priority);
      if (rc != TP_OK) return rc;
    }
    auto rc = listen(TP_SPAWN_BEFORE,[this](const auto &e){ return inspect(e); });
    if (rc != TP_OK) return rc;
    return command({"editprobe","editprobe","test.editor.run",TP_ARG_NONE,TP_DEFAULT_OP},
                   [this](auto c){ return run(c); });
  }
};
TUFF_PLUGIN_ENTRY(Editor,"test.editor","1.0.0")
