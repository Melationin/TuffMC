"""Real TUFF server: veto a plugin write, then change a furnace's burn time and yield."""
import argparse
from pathlib import Path
import shutil
import tempfile
from interaction import install
from live import check, session, string

FIXTURE = r"""
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/world.h>
#include <fstream>

struct Factory final : tp::Plugin {
  std::ofstream trace{"production.trace"};
  TpStatus onEnable() {
    for (auto kind : {TP_FUEL, TP_SMELT, TP_BLOCK_SET}) {
      auto status = listen(kind, [this](const TpEvent &e)->TpStatus {
        if (e.x != 5 || e.y != 65 || e.z != 5) return TP_OK;
        if (e.kind == TP_BLOCK_SET)
          return e.phase == TP_BEFORE && std::string_view(e.text.data,e.text.size) == "minecraft:diamond_block"
                     ? TP_DENIED : TP_OK;
        trace << (e.kind == TP_FUEL ? "fuel" : "smelt") << " " << e.phase << " "
              << e.value << " " << e.result << std::endl;
        if (e.phase == TP_AFTER) return TP_OK;
        TpEdit edit{};
        edit.fields = TP_EDIT_VALUE;
        edit.value = e.kind == TP_FUEL ? 300 : 3;
        return api().modify(api().context,e.action,&edit);
      });
      if (status != TP_OK) return status;
    }
    return command({"checkfactory","checkfactory","test.factory.use",TP_ARG_NONE,TP_DEFAULT_OP},
      [this](tp::Invocation c) {
        auto &w = *api().world;
        auto ctx = api().context;
        TpHandle world{};
        TpWorldEdit edit{{5,65,5},0,UINT32_MAX,0};
        TpWorldChange out{};
        uint32_t before{}, after{};
        bool ok = w.at(ctx,0,&world) == TP_OK &&
          w.block(ctx,world,edit.pos,&before) == TP_OK &&
          w.parse_state(ctx,{"minecraft:diamond_block",23},&edit.state) == TP_OK &&
          w.set_block(ctx,world,&edit,&out) == TP_CONFLICT &&
          w.block(ctx,world,edit.pos,&after) == TP_OK && before == after && !out.changed;
        return c.reply(ok ? "protected" : "write-failed");
      });
  }
};
TUFF_PLUGIN_ENTRY(Factory,"test.factory","1.0.0")
"""

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for name in ("server", "eula"):
        parser.add_argument("--"+name, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-factory-") as tmp:
        root = Path(tmp)
        shutil.copyfile(args.eula, root/"eula.txt")
        install(root, "test.factory", FIXTURE)
        with session(args.server.resolve(), root) as (console, admin, _):
            console.run("tp DemoAdmin 3 64 3", "commands.teleport.success")
            console.step(4)
            console.run("setblock 5 65 5 furnace", "commands.setblock.success")
            admin.send(7, string("checkfactory"))
            admin.suggest("plugi", set())
            check("protected" in admin.messages, admin.messages[-5:])
            for slot, item in enumerate(("raw_iron", "coal")):
                console.run(f"item replace block 5 65 5 container.{slot} with minecraft:{item} 1",
                            "commands.item.block.set.success")
            console.step(205)
            trace = (root/"production.trace").read_text().splitlines()
            check(trace == ["fuel 0 1600 0", "fuel 1 300 0", "smelt 0 1 0", "smelt 1 3 0"], trace)
    print("PASS block-set veto, furnace fuel 1600 -> 300, yield 1 -> 3")
