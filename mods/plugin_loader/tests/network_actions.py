"""Protocol 775. Exercise real dispatch and verify the wire after cancellation."""
from pathlib import Path
from unittest.mock import patch
import argparse
import shutil
import struct
import tempfile

import interaction
import mining
from live import check, string, vi

FIXTURE = r"""
#include <tuff_plugin/plugin.hpp>
#include <tuff_plugin/server.h>
#include <fstream>
struct Probe : tp::Plugin {
  std::ofstream out{"events.log"};
  static TpStatus TP_CALL receive(void *ptr, const TpEvent *e) {
    auto &p = *static_cast<Probe *>(ptr);
    if (!e->world.host || !e->actor.host || !e->action) return TP_FAULT;
    auto text = std::string_view(e->text.data, e->text.size);
    if (e->kind == TP_PAYLOAD) {
      if (text != "test.network:probe" || std::string_view(e->data.data, e->data.size)
          != std::string_view("a\0b", 3) || !e->readonly) return TP_FAULT;
      p.out << "binary" << std::endl;
    }
    if (e->kind == TP_CHAT || e->kind == TP_COMMAND) {
      if (p.api().server->give_levels(p.api().context, e->actor, 1) != TP_DENIED)
        return TP_FAULT;
      p.out << text << " " << e->phase << std::endl;
      if (text == "hidden") return TP_DENIED;
      if (text == "rewrite" && e->phase == TP_BEFORE) {
        auto edit = [&](std::string_view line) {
          TpEdit patch{};
          patch.fields = TP_EDIT_TEXT;
          patch.text = {line.data(), uint32_t(line.size())};
          return p.api().modify(p.api().context, e->action, &patch);
        };
        if (edit("invalid\nline") != TP_INVALID || edit("\xff") != TP_INVALID)
          return TP_FAULT;
        if (e->kind == TP_CHAT && edit(std::string(257, 'x')) != TP_INVALID)
          return TP_FAULT;
        return edit(e->kind == TP_CHAT ? "changed" : "give @s diamond 1");
      }
    }
    if (e->kind == TP_HAND_DROP || e->kind == TP_SWAP_HANDS) {
      p.out << "reject " << e->text.size << std::endl;
      return TP_DENIED;
    }
    if (e->kind == TP_CREATIVE_SLOT && e->value == 8) return TP_DENIED;
    if (e->kind == TP_SNEAK) p.out << "shift" << e->value << std::endl;
    if (e->kind == TP_SWING) p.out << "swing" << e->flags << std::endl;
    if (e->kind == TP_MOVE && e->destination[0] == 2.75) {
      p.out << "move" << std::endl;
      return TP_DENIED;
    }
    if (e->kind == TP_HELD_SLOT && e->value == 4) return TP_DENIED;
    if (e->kind == TP_MENU_CLICK) {
      p.out << "click" << e->flags << std::endl;
      return TP_DENIED;
    }
    return TP_OK;
  }
  TpStatus onEnable() {
    uint64_t token{};
    for (auto k : {TP_CHAT,TP_COMMAND,TP_PAYLOAD,TP_MENU_CLICK,TP_HELD_SLOT,TP_MOVE,TP_SWING,
                   TP_HAND_DROP,TP_SWAP_HANDS,TP_CREATIVE_SLOT,TP_SNEAK})
      if (api().listen(api().context,k,1,TP_NORMAL,0,receive,this,&token)!=TP_OK) return TP_FAULT;
    return TP_OK;
  }
};
TUFF_PLUGIN_ENTRY(Probe, "test.network", "1.0.0")
"""

class Client(mining.Miner):
    def __init__(self, *args):
        self.wire = []
        super().__init__(*args)

    def packet(self):
        kind, body = super().packet()
        self.wire.append((kind, body.getvalue()))
        return kind, body


def run(folder, game):
    m, w = game.m, game.w
    m.wire.clear()
    w.wire.clear()
    for line in ("hidden", "visible", "rewrite"):
        m.send(9, string(line) + bytes(22))
        m.send(7, string(line))
    m.send(22, string("other:probe") + b"wrong")
    m.send(22, string("test.network:probe") + b"a\0b")
    m.send(63, vi(1))
    m.send(53, struct.pack(">h", 4))
    m.send(30, struct.pack(">dddB", 2.75, 64, 3.5, 1))
    m.fence()
    w.fence()
    check(any(k == 105 and b.endswith(b"\0") for k,b in m.wire), "held slot rollback")
    check(any(k == 72 for k,b in m.wire), "movement rollback")
    chat = [b for k,b in w.wire if k == 33]
    check(any(b"visible" in b for b in chat) and not any(b"hidden" in b for b in chat), chat)
    check(any(b"changed" in b for b in chat) and not any(b"rewrite" in b for b in chat), chat)
    # The rewritten give command must still be denied for a non-operator.
    check(not m.inventory.get(0, (None, 0))[1], "command rewrite escalated authority")
    m.wire.clear()
    m.send(43, bytes([32]))
    m.send(43, bytes([0]))
    m.send(56, struct.pack(">h", 36) + bytes([7,1,0,0]))
    m.fence()
    check(m.inventory[0][:2] == (1,7), "seed creative slot")
    m.wire.clear()
    m.send(56, struct.pack(">h", 36) + bytes([8,1,0,0]))
    for action in (3,4,6):
        m.send(41, vi(action) + bytes(10))
    m.fence()
    check(sum(k == 18 for k,b in m.wire) == 4, "missing hand rollback")
    check(m.inventory[0][:2] == (1,7), "changed stack after cancellation")
    game.c.expect("unless entity @e[type=item]")
    m.wire.clear()
    for mode in range(7):
        m.send(18, bytes(2) + struct.pack(">hB", 36, 0) + vi(mode) + bytes(2))
    m.fence()
    check(sum(k == 18 for k,b in m.wire) == 7, "missing inventory resync")
    trace = (folder / "events.log").read_text().splitlines()
    check(trace.count("rewrite 0") == 2 and "changed 1" in trace and
          "give @s diamond 1 1" in trace and "rewrite 1" not in trace, trace)
    check(trace.count("shift1") == trace.count("shift0") == 1, trace)
    check(len([s for s in trace if s.startswith("reject ")]) == 3, trace)
    check(trace.count("binary") == 1 and "swing1" in trace and "move" in trace, trace)
    check(trace.count("hidden 0") == trace.count("visible 1") == 2 and "hidden 1" not in trace, trace)
    check([s for s in trace if s.startswith("click")] == [f"click{i}" for i in range(7)], trace)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-network-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        interaction.install(folder, "test.network", FIXTURE)
        with patch.object(mining, "Miner", Client), mining.arena(args.server.resolve(), folder) as game:
            run(folder, game)
    print("PASS protocol 775 network actions")
