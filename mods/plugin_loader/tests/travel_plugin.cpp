// Disposable server fixture for travel.py.
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/world.h>
#include <string>

struct Travel : tp::Plugin {
  uint32_t veto = 0;
  int driven = 0, moves = 0, mounted = 0, left = 0, teleports = 0;
  double x = 6;
  TpHandle away{}, home{}, oldBody{};
  uint64_t lease = 0;
  static TpStatus TP_CALL event(void *ptr, const TpEvent *e) {
    auto &t = *static_cast<Travel *>(ptr);
    if (e->phase == TP_AFTER) {
      if (!e->readonly || e->editable) return TP_FAULT;
      if (e->result == TP_OK) {
        if (e->kind == TP_MOUNT) ++t.mounted;
        if (e->kind == TP_DISMOUNT) ++t.left;
        if (e->kind == TP_VEHICLE_MOVE) {
          ++t.moves;
          if (e->flags == 1 && e->destination[0] == 10) ++t.driven;
        }
        if (e->kind == TP_TELEPORT && e->destination[0] == t.x) ++t.teleports;
      }
      return TP_OK;
    }
    if (t.veto == e->kind) return TP_DENIED;
    if (e->kind != TP_TELEPORT) return TP_OK;
    if (e->editable != TP_EDIT_DESTINATION) return TP_FAULT;
    TpEdit edit{};
    edit.fields = TP_EDIT_DESTINATION;
    edit.destination[0] = t.x;
    edit.destination[1] = 65;
    edit.destination[2] = 7;
    return t.api().modify(t.api().context, e->action, &edit);
  }
  TpStatus onEnable() {
    uint64_t token{};
    for (auto k : {TP_MOUNT,TP_DISMOUNT,TP_VEHICLE_MOVE,TP_TELEPORT,TP_SPAWN_BEFORE})
      if (api().listen(api().context,k,1,TP_NORMAL,0,event,this,&token) != TP_OK)
        return TP_FAULT;
    return command({"travelcheck","travelcheck","test.travel.run",TP_ARG_GREEDY,TP_DEFAULT_OP},
                   [this](tp::Invocation c){ return run(c); });
  }
  TpStatus run(tp::Invocation c) {
#define VERIFY(expr) do { if (!(expr)) return c.reply("travel-fail " + std::to_string(__LINE__) + " " #expr); } while (false)
    auto &e = *api().entity;
    auto &w = *api().world;
    auto ctx = api().context;
    TpHandle me = c.actor(), result{};
    TpEntitySnapshot p{}, snap{};
    VERIFY(e.header.size >= sizeof e && e.get(ctx, me, &p) == TP_OK);
    if (c.args() == "local") {
      home = p.world;
      const TpString cart{"minecart",8};
      TpHandle ride{};
      veto = TP_SPAWN_BEFORE;
      VERIFY(e.summon(ctx,home,cart,p.position,&ride) == TP_DENIED);
      veto = 0;
      VERIFY(e.summon(ctx,home,cart,p.position,&ride) == TP_OK);
      veto = TP_MOUNT;
      VERIFY(e.mount(ctx,me,ride) == TP_DENIED && !mounted);
      veto = 0;
      VERIFY(e.mount(ctx,me,ride) == TP_OK && mounted == 1);
      VERIFY(e.vehicle(ctx,me,&snap) == TP_OK && snap.entity.slot == ride.slot);
      int id = 0;
      VERIFY(e.passengers(ctx,ride,[](void *v,const TpEntitySnapshot *s)->TpStatus{
        *static_cast<int *>(v) = s->id;
        return TP_BUSY;
      },&id) == TP_BUSY && id == p.id);
      VERIFY(e.teleport(ctx,me,home,{4,64,4},0,0,&result) == TP_UNSUPPORTED);
      veto = TP_DISMOUNT;
      VERIFY(e.dismount(ctx,me) == TP_DENIED && !left);
      veto = 0;
      VERIFY(e.dismount(ctx,me) == TP_OK && left == 1);
      VERIFY(e.vehicle(ctx,me,&snap) == TP_NOT_LOADED);
      VERIFY(e.velocity(ctx,ride,{0.2,0,0}) == TP_OK);
      x = 200000;
      VERIFY(e.teleport(ctx,me,home,{4,64,4},0,0,&result) == TP_NOT_LOADED);
      x = 6;
      VERIFY(e.teleport(ctx,me,home,{4,64,4},0,0,&result) == TP_OK && teleports == 1);
      VERIFY(e.get(ctx,result,&snap) == TP_OK && snap.position.x == x && snap.position.y == 65);
      uint32_t count = 0;
      VERIFY(w.count(ctx,&count) == TP_OK && count > 1);
      for (uint32_t i=0; i<count; ++i) {
        TpHandle h{};
        char buf[128]{};
        uint32_t n = sizeof buf;
        VERIFY(w.at(ctx,i,&h) == TP_OK && w.dimension(ctx,h,buf,&n) == TP_OK);
        if (std::string_view(buf,n) == "minecraft:the_nether") away = h;
      }
      VERIFY(away.host && w.request(ctx,away,0,0,600,&lease) == TP_OK);
    } else if (c.args() == "drive") {
      TpHandle boat{};
      VERIFY(e.summon(ctx,home,{"oak_boat",8},p.position,&boat) == TP_OK);
      VERIFY(e.mount(ctx,me,boat) == TP_OK);
    } else if (c.args() == "park") {
      VERIFY(driven == 1 && e.vehicle(ctx,me,&snap) == TP_OK && snap.position.x == 10);
      VERIFY(e.dismount(ctx,me) == TP_OK);
    } else if (c.args() == "check") {
      VERIFY(moves && teleports == 3 && p.world.slot == home.slot);
      VERIFY(e.get(ctx,oldBody,&snap) == TP_STALE);
      VERIFY(w.release(ctx,lease) == TP_OK);
    } else {
      const bool out = c.args() == "out";
      auto target = out ? away : home;
      TpWorldChunk chunk{};
      VERIFY(w.chunk(ctx,target,0,0,&chunk) == TP_OK);
      if (!chunk.loaded) return c.reply("travel-wait");
      if (out) oldBody = p.entity;
      x = 200000;
      VERIFY(e.teleport(ctx,me,target,{4,64,4},0,0,&result) == TP_NOT_LOADED);
      VERIFY(e.get(ctx,p.entity,&snap) == TP_OK && snap.world.slot == p.world.slot);
      x = out ? 8 : 9;
      veto = TP_TELEPORT;
      VERIFY(e.teleport(ctx,me,target,{4,64,4},0,0,&result) == TP_DENIED);
      veto = 0;
      VERIFY(e.get(ctx,p.entity,&snap) == TP_OK && snap.world.slot == p.world.slot);
      VERIFY(e.teleport(ctx,me,target,{4,64,4},0,0,&result) == TP_OK);
      VERIFY(e.get(ctx,p.entity,&snap) == TP_STALE);
      VERIFY(e.get(ctx,result,&snap) == TP_OK && snap.position.x == x &&
             snap.position.y == 65 && snap.position.z == 7 && snap.world.slot == target.slot);
    }
    return c.reply("travel-pass");
  }
};
TUFF_PLUGIN_ENTRY(Travel,"test.travel","1.0.0")
