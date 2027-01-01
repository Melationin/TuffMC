"""ABI 1.3 GUI test with a dynamically loaded plugin and protocol 775 TCP."""
import argparse
import io
from pathlib import Path
import shutil
import struct
import tempfile
from interaction import install
from live import check, component, number, session, string, vi

FIXTURE = r"""
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/gui.h>
#include <fstream>
struct Fixture final : tp::Plugin {
  std::ofstream log{"gui.trace"};
  uint64_t menu{};
  static TpStatus TP_CALL handle(void *p, const TpEvent *e) {
    auto &self = *static_cast<Fixture *>(p);
    if (!e->actor.host || e->value != self.menu ||
        std::string_view(e->text.data, e->text.size) != "test.gui")
      return TP_FAULT;
    if (e->kind == TP_GUI_CLOSE) {
      self.log << "close " << e->flags << std::endl;
      return TP_OK;
    }
    self.log << "click " << e->phase << " " << e->y << " " << e->flags << std::endl;
    if (e->readonly) return TP_OK;
    if (e->editable != TP_EDIT_FLAGS) return TP_FAULT;
    if (!e->y) return TP_DENIED;
    TpEdit edit{};
    edit.fields = TP_EDIT_FLAGS;
    edit.flags = e->flags | TP_GUI_DISMISS;
    return self.api().modify(self.api().context, e->action, &edit);
  }
  TpStatus onEnable() {
    uint64_t id{};
    for (auto k : {TP_GUI_CLICK, TP_GUI_CLOSE})
      if (api().listen(api().context,k,1,TP_NORMAL,0,handle,this,&id)!=TP_OK) return TP_FAULT;
    return command({"guiprobe","guiprobe","test.gui.run",TP_ARG_NONE,TP_DEFAULT_OP},
      [this](tp::Invocation cmd) {
        TpItemStack stone{{"minecraft:stone",15},{},4,0};
        auto rc = api().gui->open(api().context,cmd.actor(),{"Probe",5},1,&stone,1,&menu);
        if (rc == TP_OK) rc = api().gui->set(api().context,menu,1,&stone,1);
        return cmd.reply(rc == TP_OK ? "gui-ok" : "gui-fail");
      });
  }
};
TUFF_PLUGIN_ENTRY(Fixture,"test.gui","1.0.0")
"""


OBSERVER = r"""
#include <tuff_plugin/plugin.hpp>
#include <fstream>
struct Observer final : tp::Plugin {
  static TpStatus TP_CALL leak(void *, const TpEvent *) {
    std::ofstream("leak") << "unexpected GUI event";
    return TP_DENIED;
  }
  TpStatus onEnable() {
    uint64_t token{};
    for (auto kind : {TP_GUI_CLICK, TP_GUI_CLOSE})
      if (api().listen(api().context,kind,1,TP_LOW,0,leak,this,&token)!=TP_OK) return TP_FAULT;
    return TP_OK;
  }
};
TUFF_PLUGIN_ENTRY(Observer,"test.observer","1.0.0")
"""


def exercise(folder, console, client):
    received = []
    packet = client.packet

    def capture():
        kind, body = packet()
        if kind in (17, 18, 59):
            received.append((kind, io.BytesIO(body.getvalue()[body.tell():])))
        return kind, body

    client.packet = capture

    def fence():
        client.suggest("plugi", set())
        result = received.copy()
        received.clear()
        return result

    client.send(7, string("guiprobe"))
    packets = fence()
    check("gui-ok" in client.messages, client.messages)
    screen = next(body for k, body in packets if k == 59)
    cid = number(screen)
    check(number(screen) == 0 and component(screen) == "Probe", "wrong screen")

    def content(packets):
        body = [body for k, body in packets if k == 18 and number(body) == cid][-1]
        state = number(body)
        check(number(body) == 45 and body.read(8) == bytes([4, 1, 0, 0]) * 2,
              "bad virtual inventory update")
        return state

    state = content(packets)
    client.send(56, struct.pack(">h", 36) + bytes([4, 1, 0, 0]))
    packets = fence()
    state = content(packets)
    # Re-read from the start, skipping virtual icons. The test player is empty.
    body = next(b for k, b in packets if k == 18)
    body.seek(0)
    check([number(body) for _ in range(3)] == [cid, state, 45], "bad correction")
    body.read(8)
    check(body.read() == bytes(44), "creative slot escaped GUI")
    for slot in (0, 1):
        client.send(18, vi(cid) + vi(state) + struct.pack(">hBBBB", slot, 0, 0, 0, 0))
        packets = fence()
        state = content(packets)
        closed = any(k == 17 and number(b) == cid for k, b in packets)
        trace = (folder / "gui.trace").read_text().splitlines()
        check(closed == bool(slot), (slot, closed, trace))
    check(trace == ["click 0 0 0", "click 1 0 0", "click 0 1 0", "click 1 1 256",
                    "close 6"], trace)
    client.send(7, string("guiprobe"))
    packets = fence()
    cid = number(next(b for k, b in packets if k == 59))
    console.run("plugin disable test.gui", r"PLUGIN OK disable test\.gui$")
    check(any(k == 17 and number(b) == cid for k, b in fence()), "retire did not close")
    check(not (folder / "leak").exists(), "other plugin observed private GUI")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="gui-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        install(folder, "test.gui", FIXTURE)
        install(folder, "test.observer", OBSERVER)
        (folder / "plugins.enabled").write_text("test.gui\ntest.observer\n")
        with session(args.server.resolve(), folder) as (console, admin, _guest):
            exercise(folder, console, admin)
        print("GUI TCP plugin passed")
