// Dynamic plugin loaded by containers.py. No simulated inventory or fake World.
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/inventory.h>
#include <string>

template<size_t N> constexpr TpString str(const char (&s)[N]) { return {s, N - 1}; }

class Containers final : public tp::Plugin {
  TpContainerView saved{};
  TpStatus run(tp::Invocation cmd) {
#define CHECK(x) do { if (!(x)) return cmd.reply("containers-fail " #x); } while (false)
    auto ctx = api().context;
    auto &w = *api().world;
    auto &inv = *api().inventory;
    CHECK(inv.header.major == 1 && inv.header.minor >= 1 &&
          inv.header.size >= TP_END(TpInventoryApi, container_replace));
    TpHandle world{};
    CHECK(w.at(ctx, 0, &world) == TP_OK);
    constexpr TpWorldPos left{4,64,6}, right{5,64,6}, barrel{8,64,6},
                         hopper{8,63,6}, comparator{9,64,6};
    auto set = [&](TpWorldPos pos, TpString state) {
      TpWorldEdit edit{pos,0,UINT32_MAX,0};
      TpWorldChange result{};
      return w.parse_state(ctx,state,&edit.state) == TP_OK &&
             w.set_block(ctx,world,&edit,&result) == TP_OK;
    };
    auto view = [&](TpWorldPos pos, TpContainerView &v) {
      return inv.container_view(ctx,world,pos,&v);
    };
    char data[1024], buf[1024], bytes[16];
    TpItemStack empty{}, stone{str("minecraft:stone"),{},17,0}, tagged{}, out{};
    uint32_t n = sizeof(data);
    auto value = str("a\0b");
    CHECK(inv.data_set(ctx,&stone,str("mark"),&value,&tagged,data,&n) == TP_OK);
    auto marked = [&](unsigned count) {
      uint32_t len = sizeof(bytes);
      return out.count == count && std::string_view(out.id.data,out.id.size) == "minecraft:stone" &&
             inv.data_get(ctx,&out,str("mark"),bytes,&len) == TP_OK &&
             std::string_view(bytes,len) == std::string_view("a\0b",3);
    };
    TpContainerView a{}, b{};
    auto read = [&](const TpContainerView &v, unsigned slot) {
      n = sizeof(buf);
      return inv.container_read(ctx,&v,slot,&out,buf,&n);
    };
    if (cmd.args() == "setup") {
      CHECK(view({30000000,64,6},a) == TP_INVALID);
      CHECK(view({20000000,64,6},a) == TP_NOT_LOADED);
      CHECK(inv.container_view(ctx,{},left,&a) == TP_STALE);
      CHECK(set(left,str("minecraft:chest[facing=north]")));
      CHECK(view(left,a) == TP_OK && a.kind == TP_STORAGE_CHEST && a.slots == 27);
      CHECK(set(left,str("minecraft:air")));
      CHECK(view(left,b) == TP_UNSUPPORTED);
      CHECK(set(left,str("minecraft:chest[facing=north]")));
      CHECK(view(left,b) == TP_OK && a.first_identity != b.first_identity);
      CHECK(inv.container_replace(ctx,&a,0,&empty,&stone) == TP_STALE);
      CHECK(set(right,str("minecraft:chest[type=right,facing=north]")));
      CHECK(read(b,0) == TP_STALE);
      CHECK(view(left,a) == TP_OK && view(right,b) == TP_OK && a.slots == 54 &&
            a.first_identity == b.first_identity && a.second_identity == b.second_identity);
      CHECK(set(hopper,str("minecraft:hopper[facing=down]")));
      CHECK(set(barrel,str("minecraft:barrel")));
      CHECK(set({9,63,6},str("minecraft:stone")));
      CHECK(set(comparator,str("minecraft:comparator[facing=west]")));
      CHECK(view(hopper,a) == TP_OK && a.slots == 5 && a.kind == TP_STORAGE_HOPPER);
      CHECK(inv.container_replace(ctx,&a,4,&empty,&stone) == TP_OK);
      CHECK(view(hopper,a) == TP_OK && read(a,4) == TP_OK && out.count == 17);
      CHECK(inv.container_replace(ctx,&a,4,&out,&empty) == TP_OK);
      CHECK(view(barrel,saved) == TP_OK && saved.kind == TP_STORAGE_BARREL && saved.slots == 27);
    } else if (cmd.args() == "write") {
      CHECK(read(saved,0) == TP_STALE);
      CHECK(view(left,a) == TP_OK && view(right,b) == TP_OK);
      CHECK(read(a,54) == TP_INVALID);
      auto invalid = stone;
      invalid.count = 65;
      CHECK(inv.container_replace(ctx,&a,53,&empty,&invalid) == TP_INVALID);
      CHECK(inv.container_replace(ctx,&a,53,&empty,&tagged) == TP_OK);
      CHECK(read(b,0) == TP_STALE);
      CHECK(view(right,b) == TP_OK && read(b,0) == TP_OK && !out.count);
      n = 0;
      CHECK(inv.container_read(ctx,&b,53,&out,nullptr,&n) == TP_SHORT && n > 15);
      CHECK(read(b,53) == TP_OK && marked(17));
      CHECK(inv.container_replace(ctx,&b,53,&stone,&empty) == TP_CONFLICT);
      CHECK(inv.container_replace(ctx,&b,0,&empty,&stone) == TP_OK);
      CHECK(read(b,53) == TP_STALE);
      CHECK(view(barrel,a) == TP_OK && inv.container_replace(ctx,&a,0,&empty,&tagged) == TP_OK);
    } else if (cmd.args() == "reload") {
      CHECK(view(left,a) == TP_OK && a.slots == 54 && read(a,0) == TP_OK &&
            out.count == 17 && std::string_view(out.id.data,out.id.size) == "minecraft:stone");
      CHECK(read(a,53) == TP_OK && !out.count);
      unsigned total = 0;
      for (auto pos : {barrel, hopper}) {
        CHECK(view(pos,b) == TP_OK);
        for (unsigned slot = 0; slot < b.slots; ++slot) {
          CHECK(read(b,slot) == TP_OK);
          if (!out.count) continue;
          CHECK(marked(out.count));
          total += out.count;
        }
      }
      CHECK(total == 17);
    } else if (cmd.args() == "verify") {
      CHECK(view(hopper,a) == TP_OK && read(a,0) == TP_OK && marked(1));
      CHECK(view(barrel,a) == TP_OK && read(a,0) == TP_OK && marked(16));
      uint32_t state{};
      n = sizeof(buf);
      CHECK(w.block(ctx,world,comparator,&state) == TP_OK &&
            w.describe_state(ctx,state,buf,&n) == TP_OK &&
            std::string_view(buf,n).find("powered=true") != std::string_view::npos);
      TpInventoryView menu{};
      CHECK(inv.view(ctx,cmd.actor(),&menu) == TP_OK && menu.kind == TP_MENU_DOUBLE);
      n = sizeof(buf);
      CHECK(inv.read(ctx,&menu,TP_INV_MENU,53,&out,buf,&n) == TP_OK && marked(17));
      CHECK(view(right,b) == TP_OK && inv.container_replace(ctx,&b,53,&out,&empty) == TP_OK);
      CHECK(inv.read(ctx,&menu,TP_INV_MENU,53,&out,buf,&n) == TP_STALE);
      CHECK(inv.view(ctx,cmd.actor(),&menu) == TP_OK);
      CHECK(inv.read(ctx,&menu,TP_INV_MENU,53,&out,buf,&n) == TP_OK && !out.count);
    } else return TP_INVALID;
    return cmd.reply("containers-ok");
#undef CHECK
  }
public:
  TpStatus onEnable() {
    return command({"storageprobe","storageprobe","test.containers.run",TP_ARG_WORD,TP_DEFAULT_OP},
                   [this](tp::Invocation cmd) { return run(cmd); });
  }
};
TUFF_PLUGIN_ENTRY(Containers,"test.containers","1.0.0")
