"""PL-062..064. Run with --server /path/to/tuff_server --eula accepted/eula.txt.
Builds a tiny Linux test plugin against this checkout. Uses mining.py's real
protocol 775 clients, off-line accounts, temporary flat world and TCP fences.
"""
import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from unittest.mock import patch
import mining
from mining import arena, check, coords, vi

FIXTURE = r"""
#include <tuff_plugin/plugin.hpp>
#include <fstream>
struct Fixture final : tp::Plugin {
  std::ofstream trace{"interaction.tsv"};
  static TpStatus TP_CALL record(void *self, const TpEvent *e) noexcept {
    if (!e->actor.host || !e->action || e->source != TP_PLAYER ||
        e->readonly != (e->phase == TP_AFTER)) return TP_FAULT;
    auto &out = static_cast<Fixture *>(self)->trace;
    unsigned kind = 0, mask = 0;
    std::ifstream("deny") >> kind >> mask;
    const bool veto = !e->readonly && kind == e->kind && (e->flags & mask) == mask;
    out << e->kind << ' ' << e->phase << ' ' << e->x << ' ' << e->y << ' '
        << e->z << ' ' << e->flags << ' ' << e->value << ' ' << e->action
        << ' ' << e->result << ' ' << veto << ' '
        << std::string_view(e->text.data ? e->text.data : "", e->text.size) << std::endl;
    return veto ? TP_DENIED : TP_OK;
  }
  TpStatus onEnable() {
    uint64_t token{};
    for (auto kind : {TP_INTERACT, TP_PLACE, TP_BUCKET})
      if (api().listen(api().context, kind, 1, TP_NORMAL, 0, record, this, &token) != TP_OK)
        return TP_FAULT;
    return TP_OK;
  }
};
TUFF_PLUGIN_ENTRY(Fixture, "test.interaction", "1.0.0")
"""

# 26.1 protocol775/items.tsv and packet_ids.tsv
STONE, FLOWER, DOOR, EMPTY, WATER, SNOW, BED = 1, 525, 781, 1013, 1014, 1016, 1101
LAVA, COD = 1015, 1022
INTERACT, PLACE, BUCKET = 7, 8, 9
BLOCK, ITEM, AIR, SECOND, FILL, CAULDRON = 2, 4, 8, 16, 32, 64


class Builder(mining.Miner):
    def block(self, pos, state):
        if pos[0] == 2 and 63 <= pos[1] <= 65 and 1 <= pos[2] <= 3:
            self.blocks[pos] = state
            self.event("block", pos, state)


def install(folder, plugin="test.interaction", fixture=FIXTURE):
    package = folder / "plugins" / plugin
    package.mkdir(parents=True)
    (package / "plugin.toml").write_text(f"""[plugin]
schema = 1
id = "{plugin}"
version = "1.0.0"
abi_major = 1
min_abi_minor = 4
[library]
linux_x86_64 = "fixture.so"
""")
    (folder / "plugins.enabled").write_text(plugin + "\n")
    subprocess.run(["g++", "-std=c++20", "-shared", "-fPIC", "-fvisibility=hidden",
                    "-I", Path(__file__).resolve().parents[1] / "sdk/include",
                    "-x", "c++", "-", "-o", package / "fixture.so"],
                   input=fixture, text=True, check=True)


def exercise(folder, game):
    m, c = game.m, game.c
    trace = folder / "interaction.tsv"
    seen = set()

    def equip(item, off=False, count=1):
        payload = vi(count) + vi(item) + vi(0) + vi(0) if count else vi(0)
        m.send(56, struct.pack(">h", 45 if off else 36) + payload)
        m.fence()
        check(m.inventory[40 if off else 0][:2] == (item, count), "creative fixture")

    def use(pos, kind, mask, target, *, off=False, veto=True, expected=None, repair=None):
        slot = 40 if off else 0
        before = m.inventory[slot]
        (folder / "deny").write_text(f"{kind if veto else 0} {mask}")
        start = len(m.events)
        offset = len(trace.read_text().splitlines())
        m.sequence += 1
        if pos is None:
            m.send(67, vi(int(off)) + vi(m.sequence) + struct.pack(">ff", 0, 90))
        else:
            x, y, z = pos
            m.send(66, vi(int(off)) + struct.pack(">QBfff??", x << 38 | z << 12 | y,
                                                   1, .5, 1., .5, False, False) + vi(m.sequence))
        m.fence()
        events = m.events[start:]
        ack = events.index(("ack", m.sequence))
        lines = trace.read_text().splitlines()[offset:]
        rows = [list(map(int, line.split()[:10])) for line in lines]
        check(all(r[6] == before[1] for r in rows), "stack count snapshot")
        check(all(line.split()[10].startswith("minecraft:") for line in lines if before[1]),
              "missing item/block id")
        print("ACTIONS", rows, flush=True)
        pre = [r for r in rows if not r[1]]
        check(pre and all((r[5] & 1) == int(off) for r in rows), "hand")
        check(len({r[7] for r in pre}) == len(pre) and all(r[7] not in seen for r in pre),
              "reused action id")
        seen.update(r[7] for r in pre)
        selected = [r for r in pre if r[0] == kind and r[5] & mask == mask]
        check(len(selected) == 1 and selected[0][9] == int(veto), "decision")
        if target:
            check(tuple(selected[0][2:5]) == target, "wrong affected cell")
        for r in pre:
            posts = [p for p in rows if p[1] and p[7] == r[7]]
            check(len(posts) == 1 - r[9], "unpaired event")
            if posts:
                check(posts[0][2:8] == r[2:8], "changed action snapshot")
                if veto:
                    check(posts[0][8] != 0, "cancelled action reported success")
                elif r == selected[0]:
                    check(posts[0][8] == 0, "native operation failed")
        if veto:
            check(pre[-1] == selected[0], "veto fell through")
            check(("slot", slot, *before[:2], before[2].hex()) in events[:ack]
                  and m.inventory[slot] == before, "missing inventory correction")
            for cell in (target, repair):
                if cell:
                    check(any(e[:2] == ("block", cell) for e in events[:ack]),
                          f"missing block repair at {cell}")
        if expected:
            check(m.inventory[slot][:2] == expected, "wrong consumption")
        game.sync()
        return pre

    def expect(pos, block):
        c.expect(f"if block {coords(pos)} {block}")

    floor, cell, upper = (2, 63, 1), (2, 64, 1), (2, 65, 1)
    equip(STONE, count=3)
    equip(STONE, True, 2)
    game.mode("survival")
    use(floor, INTERACT, ITEM, floor, off=True)
    use(floor, PLACE, 0, cell, off=True)
    expect(cell, "air")
    use(floor, PLACE, 0, cell, off=True, veto=False, expected=(STONE, 1))
    expect(cell, "stone")
    check(m.inventory[0][:2] == (STONE, 3), "main hand changed")
    game.mode("creative")
    c.run("setblock 2 64 1 air", "commands.setblock.success")

    for item, second, name in [(DOOR, upper, "oak_door"), (BED, (2, 64, 2), "red_bed"),
                               (FLOWER, upper, "sunflower")]:
        if item == FLOWER:
            c.run("setblock 2 63 1 dirt", "commands.setblock.success")
        equip(item)
        game.mode("survival")
        use(floor, INTERACT, ITEM, floor, repair=second)
        batch = use(floor, PLACE, SECOND, second, repair=cell)
        check([tuple(r[2:5]) for r in batch if r[0] == PLACE] == [cell, second], "footprint")
        expect(cell, "air")
        expect(second, "air")
        use(floor, PLACE, SECOND, second, veto=False, expected=(None, 0))
        expect(cell, name)
        expect(second, name)
        game.mode("creative")
        c.run("setblock 2 64 1 air", "commands.setblock.success")
        expect(second, "air")

    game.place(cell, "lever[face=floor]")
    equip(None, count=0)
    use(cell, INTERACT, BLOCK, cell)
    expect(cell, "lever[powered=false]")
    use(cell, INTERACT, BLOCK, cell, veto=False)
    expect(cell, "lever[powered=true]")
    game.place(cell, "cauldron")
    equip(WATER, True)
    game.mode("survival")
    use(cell, BUCKET, CAULDRON, cell, off=True)
    expect(cell, "cauldron")
    use(cell, BUCKET, CAULDRON, cell, off=True, veto=False, expected=(EMPTY, 1))
    expect(cell, "water_cauldron")
    use(cell, BUCKET, FILL, cell, off=True)
    use(cell, BUCKET, FILL, cell, off=True, veto=False, expected=(WATER, 1))
    expect(cell, "cauldron")
    game.mode("creative")
    c.run("setblock 2 64 1 air", "commands.setblock.success")
    equip(SNOW)
    game.mode("survival")
    use(floor, BUCKET, 0, cell)
    expect(cell, "air")
    use(floor, BUCKET, 0, cell, veto=False, expected=(EMPTY, 1))
    expect(cell, "powder_snow")

    feet = (2, 64, 3)
    use(None, INTERACT, AIR, None, off=True, repair=feet)
    use(None, BUCKET, 0, feet, off=True)
    expect(feet, "air")
    use(None, BUCKET, 0, feet, off=True, veto=False, expected=(EMPTY, 1))
    expect(feet, "water")
    use(None, BUCKET, FILL, feet, off=True)
    expect(feet, "water")
    use(None, BUCKET, FILL, feet, off=True, veto=False, expected=(WATER, 1))
    expect(feet, "air")

    # Keep the simulation frozen between the two clips. No fluid propagation
    # or mob tick can hide an extra placement/spawn from these checks.
    for item, block in [(LAVA, "lava"), (COD, "water")]:
        game.mode("creative")
        equip(item)
        game.mode("survival")
        # Cast from above the destination, without overlapping the new fluid.
        # Frozen ticks still process player contact and knockback. Casting
        # from inside lava can shift a later ray into a neighbouring cell.
        c.run("tp DemoGuest 2.5 65.25 3.5", "commands.teleport.success")
        m.fence()
        m.send(30, struct.pack(">dddB", 2.5, 65.25, 3.5, 0))
        m.fence()
        use(None, BUCKET, 0, feet)
        expect(feet, "air")
        if item == COD:
            c.expect("unless entity @e[type=cod,x=2,y=64,z=3,distance=..2]")
        use(None, BUCKET, 0, feet, veto=False, expected=(EMPTY, 1))
        expect(feet, block)
        if item == COD:
            c.expect("if entity @e[type=cod,x=2,y=64,z=3,distance=..2]")
        use(None, BUCKET, FILL, feet, veto=False,
            expected=(WATER if item == COD else LAVA, 1))
        expect(feet, "air")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl062-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        install(folder)
        with patch.object(mining, "Miner", Builder), arena(args.server.resolve(strict=True), folder) as game:
            exercise(folder, game)
    print("PASS PL-062..064 protocol 775")
