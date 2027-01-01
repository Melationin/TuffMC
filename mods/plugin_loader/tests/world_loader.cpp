#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/world.h>
#include <tuff_plugin/entity.h>
#include <tuff_plugin/server.h>
#include <tuff_plugin/inventory.h>
#include <cstring>
#include <string>

template<size_t N> constexpr TpString s(const char (&x)[N]) { return {x,N-1}; }
struct Probe : tp::Plugin {
  int spawns{}, damage{}, removed{}, loads{}, teleports{};
  static TpStatus TP_CALL onAction(void *ptr, const TpEvent *ev) {
    auto &p = *static_cast<Probe *>(ptr);
    if (ev->phase == TP_AFTER) {
      if (!ev->readonly || !ev->world.host) return TP_FAULT;
      switch (ev->kind) {
        case TP_SPAWN: ++p.spawns; break;
        case TP_REMOVE: ++p.removed; break;
        case TP_DAMAGE: ++p.damage; break;
        case TP_TELEPORT: ++p.teleports; break;
        case TP_CHUNK_LOAD: ++p.loads; break;
      }
    }
    return TP_OK;
  }
  TpStatus onEnable() {
    uint64_t token;
    for (auto k : {TP_SPAWN, TP_REMOVE, TP_DAMAGE, TP_TELEPORT, TP_CHUNK_LOAD})
      if (api().listen(api().context,k,1,TP_NORMAL,0,onAction,this,&token)!=TP_OK) return TP_FAULT;
    return command({"domainprobe","domainprobe","test.domains.run",TP_ARG_GREEDY,TP_DEFAULT_OP},
                   [this](tp::Invocation c){ return test(c); });
  }
  TpStatus test(tp::Invocation c) {
#define VERIFY(x) do { if (!(x)) return c.reply("failed " + std::to_string(__LINE__) + " " #x); } while(false)
    void *ctx = api().context;
    auto &w = *api().world;
    auto &e = *api().entity;
    auto &b = *api().server;
    auto &i = *api().inventory;
    TpHandle level{};
    auto me = c.actor();
    uint32_t n = 0;
    VERIFY(w.count(ctx,&n)==TP_OK && n>0 && w.at(ctx,0,&level)==TP_OK);
    TpWorldInfo info{};
    VERIFY(w.info(ctx,level,&info)==TP_OK && info.min_y==-64 && info.max_y==320);
    TpWorldPos pos{8,64,8};
    TpWorldChunk chunk{};
    VERIFY(w.chunk(ctx,level,0,0,&chunk)==TP_OK && chunk.loaded);
    uint32_t chest, gold, air;
    VERIFY(w.parse_state(ctx,s("minecraft:chest"),&chest)==TP_OK);
    VERIFY(w.parse_state(ctx,s("minecraft:gold_block"),&gold)==TP_OK);
    VERIFY(w.parse_state(ctx,s("minecraft:air"),&air)==TP_OK);
    const auto value = s("v1\0x");
    auto obj = s("demo");
    auto holder = s("DemoAdmin");
    char buf[128]{};
    n = sizeof buf;
    auto saved = e.get_data(ctx,me,buf,&n);
    int32_t points = 42;
    TpEntitySnapshot pl{};
    VERIFY(e.get(ctx,me,&pl)==TP_OK);
    if (c.args()=="store") {
      int32_t rc{};
      TpHandle guest{};
      VERIFY(b.find_player(ctx,s("DemoGuest"),&guest)==TP_OK);
      VERIFY(b.dispatch(ctx,guest,s("time set 123"),&rc)==TP_DENIED);
      VERIFY(b.dispatch(ctx,{},s("time set 123"),&rc)==TP_OK);
      VERIFY(b.dispatch(ctx,me,s("time query gametime"),&rc)==TP_OK && rc==info.game_time);
      VERIFY(b.dispatch(ctx,{},s("plugin disable test.domains"),&rc)==TP_DENIED);
      VERIFY(saved==TP_NOT_LOADED);
      VERIFY(e.put_data(ctx,me,value)==TP_OK);
      VERIFY(w.set_day_time(ctx,level,1234)==TP_OK);
      VERIFY(w.set_weather(ctx,level,TP_WEATHER_RAIN,1000)==TP_OK);
      TpWorldEdit edit[]{{pos,chest,air,0},{{9,64,8},gold,air,0},{{16,64,8},gold,air,0}};
      TpWorldProgress progress{};
      VERIFY(w.batch(ctx,level,edit,3,3,&progress)==TP_OK && progress.completed==2 && progress.changed==2);
      TpWorldChange changed{};
      VERIFY(w.set_block(ctx,level,edit,&changed)==TP_CONFLICT);
      VERIFY(w.put_data(ctx,level,pos,value)==TP_OK);
      n = sizeof buf;
      VERIFY(w.get_data(ctx,level,pos,buf,&n)==TP_OK && n==4 && !memcmp(buf,value.data,4));
      uint64_t lease{};
      VERIFY(w.request(ctx,level,5,5,10,&lease)==TP_OK);
      VERIFY(w.release(ctx,lease)==TP_OK && w.release(ctx,lease)==TP_STALE);
      VERIFY(b.objective(ctx,obj,s("Points"),0)==TP_OK);
      VERIFY(b.display_objective(ctx,1,obj)==TP_OK);
      VERIFY(b.set_score(ctx,obj,holder,&points)==TP_OK);
      VERIFY(b.team(ctx,obj,0)==TP_OK && b.membership(ctx,obj,holder,0)==TP_OK);
      TpInventoryView inventory{};
      VERIFY(i.view(ctx,me,&inventory)==TP_OK && inventory.slots==46);
      TpHandle pig{};
      auto before = spawns;
      VERIFY(e.summon(ctx,level,s("pig"),{7,64,7},&pig)==TP_OK && spawns==before+1);
      TpEntitySnapshot snap{};
      VERIFY(e.get(ctx,pig,&snap)==TP_OK && snap.health>2);
      VERIFY(e.by_uuid(ctx,level,snap.uuid,&snap)==TP_OK);
      VERIFY(e.by_id(ctx,level,snap.id,&snap)==TP_OK);
      TpEffect fx{100,1,0,1,1}, result{};
      VERIFY(e.apply_effect(ctx,pig,s("speed"),&fx)==TP_OK);
      VERIFY(e.effect(ctx,pig,s("speed"),&result)==TP_OK && result.amplifier==1);
      VERIFY(e.apply_effect(ctx,pig,s("speed"),nullptr)==TP_OK);
      TpEntityDamage hit{};
      VERIFY(e.damage(ctx,pig,TP_DAMAGE_GENERIC,2,{},&hit)==TP_OK && hit.accepted && damage);
      VERIFY(e.heal(ctx,pig,1)==TP_OK);
      TpHandle moved{};
      VERIFY(e.teleport(ctx,pig,level,{6,64,7},0,0,&moved)==TP_OK && teleports);
      VERIFY(e.get(ctx,moved,&snap)==TP_OK && snap.position.x==6);
      VERIFY(e.remove(ctx,moved)==TP_OK && e.get(ctx,moved,&snap)==TP_STALE && removed);
      VERIFY(e.summon(ctx,level,s("pig"),{7,64,7},&pig)==TP_OK);
      VERIFY(e.put_data(ctx,pig,value)==TP_OK);
    } else if (c.args()=="load") {
      VERIFY(saved==TP_OK && n==4 && !memcmp(buf,value.data,4));
      VERIFY(e.put_data(ctx,me,{})==TP_OK);
      n=sizeof buf;
      VERIFY(w.get_data(ctx,level,pos,buf,&n)==TP_OK && n==4 && !memcmp(buf,value.data,4));
      TpWorldEdit edit{pos,air,chest,0};
      TpWorldChange changed{};
      VERIFY(w.set_block(ctx,level,&edit,&changed)==TP_OK && changed.changed);
      edit = {pos,chest,air,0};
      VERIFY(w.set_block(ctx,level,&edit,&changed)==TP_OK);
      VERIFY(w.get_data(ctx,level,pos,buf,&n)==TP_STALE);
      points=0;
      VERIFY(b.score(ctx,obj,holder,&points)==TP_OK && points==42);
      VERIFY(b.membership(ctx,obj,holder,1)==TP_OK && b.team(ctx,obj,1)==TP_OK);
      VERIFY(b.objective(ctx,obj,{},1)==TP_OK);
      TpHandle pig{};
      TpEntityBox area{{6,63,6},{8,66,8}};
      VERIFY(e.query(ctx,level,&area,s("pig"),[](void *p,const TpEntitySnapshot *snap)->TpStatus{
        *static_cast<TpHandle *>(p)=snap->entity;return TP_OK;
      },&pig)==TP_OK && pig.host);
      n=sizeof buf;
      VERIFY(e.get_data(ctx,pig,buf,&n)==TP_OK && n==4 && !memcmp(buf,value.data,4));
    } else {
      VERIFY(saved==TP_NOT_LOADED);
      VERIFY(b.score(ctx,obj,holder,&points)==TP_NOT_LOADED);
    }
    return c.reply("domain-pass");
  }
};
TUFF_PLUGIN_ENTRY(Probe,"test.domains","1.0.0")
