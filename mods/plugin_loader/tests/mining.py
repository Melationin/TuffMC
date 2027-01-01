"""PL-046 real protocol 775 mining. Redirect stdout to retain console and wire traces.

Supply --server (loader only), --protection and --apple (package directories),
--eula (existing accepted file), optionally --plain and --combo. Use --baseline-only
to exercise the native matrix without installing packages on an earlier build.
"""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from unittest.mock import patch

sys.dont_write_bytecode = True
import live
from live import check, number, read, vi

# 26.1 protocol775/items.tsv, packet_ids.tsv and ComponentId::Damage.
APPLE, PICK, STONE = 894, 939, 1
COBBLESTONE, DIRT = 35, 28
INSIDE, OUTSIDE = (1, 64, 1), (3, 64, 1)
PROTECTION, REWARD = "demo.protection", "demo.apple_reward"


# Only inspect drops near the arena. Other loaded chunks may spawn unrelated items.
ITEMS = "@e[type=item,x=2,y=64,z=2,distance=..7]"


def single_item(name):
    return ITEMS[:-1] + ',nbt={Item:{id:"minecraft:' + name + '",count:1}}]'


def coords(pos):
    return " ".join(map(str, pos))


class Miner(live.Player):
    def __init__(self, *args):
        self.events = []
        self.inventory = {}
        self.blocks = {}
        self.sequence = 0
        self.stats = {}
        self.stat_packets = 0
        super().__init__(*args)

    def event(self, *fields):
        self.events.append(fields)
        print(self.name, *fields)

    def block(self, pos, state):
        if 0 <= pos[0] <= 12 and 64 <= pos[1] <= 65 and pos[2] == 1:
            self.blocks[pos] = state
            self.event("block", pos, state)

    def packet(self):
        kind, body = super().packet()
        if not self.teleported:
            return kind, body
        start = body.tell()
        if kind == 3:
            self.stat_packets += 1
            for _ in range(number(body)):
                key = number(body), number(body)
                self.stats[key] = number(body)
                self.event("stat", key, self.stats[key])
        elif kind == 4:
            self.event("ack", number(body))
        elif kind in (5, 8):
            if kind == 5:
                breaker = number(body)
            packed = int.from_bytes(read(body, 8), "big")
            pos = packed >> 38, packed & 4095, packed >> 12 & 0x3ffffff
            if kind == 5:
                self.event("crack", pos, read(body, 1)[0], breaker)
            else:
                self.block(pos, number(body))
        elif kind == 84:
            section = int.from_bytes(read(body, 8), "big")
            if section == 4:  # All fixtures are in section (0,4,0).
                for _ in range(number(body)):
                    cell = number(body)
                    self.block((cell >> 8 & 15, 64 + (cell & 15), cell >> 4 & 15), cell >> 12)
        elif kind == 108:
            slot, count = number(body), number(body)
            item = number(body) if count else None
            patch_bytes = body.read()
            self.inventory[slot] = item, count, patch_bytes
            self.event("slot", slot, item, count, patch_bytes.hex())
        body.seek(start)
        return kind, body

    def mined(self):
        count = self.stat_packets
        self.send(12, vi(1))  # REQUEST_STATS
        self.fence()
        check(self.stat_packets > count, "no stats response")
        return self.stats.get((0, 1), 0)  # minecraft:mined, minecraft:stone

    def count(self, item_id):
        return sum(n for item, n, _ in self.inventory.values() if item == item_id)

    def apples(self):
        return self.count(APPLE)

    def fence(self):
        self.suggest("plugi", set())

    def dig(self, pos, action=0, broken=False):
        self.sequence += 1
        packed = pos[0] << 38 | pos[2] << 12 | pos[1]
        self.event("send", self.sequence, action, pos)
        start = len(self.events)
        self.send(41, vi(action) + struct.pack(">QB", packed, 1) + vi(self.sequence))
        self.fence()
        events = self.events[start:]
        replies = [e for e in events if e[0] == "ack" or e[:2] == ("block", pos)]
        check(len(replies) >= 2 and replies[0][:2] == ("block", pos)
              and (replies[0][2] == 0) == broken and replies[1] == ("ack", self.sequence),
              f"direct update then ACK expected, broken={broken}: {events}")

    def verify_stream(self, observer=False):
        acks = [e[1] for e in self.events if e[0] == "ack"]
        check(acks == list(range(1, self.sequence + 1)), f"{self.name} ACKs {acks}")
        if not observer:
            check(not any(e[0] == "crack" for e in self.events), "own crack echoed")


class Trace(live.Console):
    def __init__(self, proc):
        def lines():
            for line in proc.stdout:
                print("SERVER", line.rstrip(), flush=True)
                yield line
        super().__init__(SimpleNamespace(stdout=lines()))
        self.proc = proc

    def run(self, command, *args, **kwargs):
        if command:
            print(">", command, flush=True)
        return super().run(command, *args, **kwargs)

    def expect(self, condition):
        self.run("execute " + condition, r"commands\.execute\.conditional\.pass")

    def plugin(self, verb, name):
        self.run(f"plugin {verb} {name}", rf"PLUGIN OK {verb} {re.escape(name)}$")


@contextmanager
def arena(server, folder, restart=False):
    # Reuse the real live.py login, two clients, OP, freeze, TCP fences and shutdown.
    with patch.object(live, "Player", Miner), patch.object(live, "Console", Trace), \
            live.session(server, folder) as (c, watcher, miner):
        if not restart:
            c.run("forceload add 0 0 15 15", "commands.forceload.added")
            c.run("setworldspawn 100 64 100", "commands.setworldspawn.success")
            c.run("fill 0 63 0 12 63 12 stone", "commands.fill.success")
        for player, x in ((miner, 2.5), (watcher, 4.5)):
            c.run(f"tp {player.name} {x} 64 3.5", "commands.teleport.success")
            player.fence()
            player.send(30, struct.pack(">dddB", x, 64, 3.5, 1))
        c.step(10)
        game = Game(c, miner, watcher)
        game.sync()
        yield game
        game.sync()


class Game:
    def __init__(self, console, miner, watcher):
        self.c, self.m, self.w = console, miner, watcher

    def sync(self):
        for player in (self.m, self.w):
            player.fence()
            player.verify_stream(player is self.w)
        check(not self.w.apples(), "observer received reward")

    def mode(self, mode):
        self.c.run(f"gamemode {mode} DemoGuest", "commands.gamemode.success")
        self.sync()

    def place(self, pos, block="stone"):
        self.c.run(f"setblock {coords(pos)} {block}", "commands.setblock.success")
        self.c.step(1)
        self.sync()
        self.c.expect(f"if block {coords(pos)} {block.split('{')[0]}")
        state = self.m.blocks.get(pos)
        check(state and self.w.blocks.get(pos) == state, f"fixture not observed {pos}: {state}")
        return state

    def result(self, pos, state, apples):
        self.c.step(2)
        self.sync()
        check(self.m.blocks.get(pos) == self.w.blocks.get(pos) == state,
              f"clients disagree at {pos}, expected {state}")
        self.c.expect(f"{'unless' if state else 'if'} block {coords(pos)} air")
        check(self.m.apples() == apples, f"expected {apples} apples, got {self.m.inventory}")

    def direct(self, pos, success, reward=0, action=0):
        state = self.m.blocks[pos]
        before = self.m.apples()
        start = len(self.m.events)
        self.m.dig(pos, action, success or state == 0)
        self.result(pos, 0 if success else state, before + reward)
        if not success:
            updates = [e for e in self.m.events[start:] if e[:2] == ("block", pos)]
            check(updates == [("block", pos, state)], f"duplicate correction {updates}")

    def drop(self, item_id, name, expected=True):
        # Both inventories start without this item. Frozen world + TCP fences
        # let us account for either player picking it up before the assertion.
        picked = [p.count(item_id) for p in (self.m, self.w)]
        print("drop", name, "guest/admin", picked, "expected", int(expected))
        check(sum(picked) <= int(expected), f"unexpected {name} pickups {picked}")
        if expected and not sum(picked):
            selector = single_item(name)
            self.c.run("execute if entity " + selector, r"commands\.execute\.conditional\.pass_count 1$")
            self.c.run("kill " + selector, "commands.kill.success.single")
            self.c.step(2)
            self.sync()
        self.c.expect("unless entity " + ITEMS)
        for player, count in zip((self.m, self.w), picked):
            if count:
                self.c.run(f"clear {player.name} {name}", "commands.clear.success")
        self.sync()
        check(not self.m.count(item_id) and not self.w.count(item_id), f"leftover {name}")

    def survival(self, pos, success, delayed=False, reward=0):
        self.mode("survival")
        self.c.step(2)
        self.m.send(30, struct.pack(">dddB", 2.5, 64, 3.5, 1))
        self.c.run("give DemoGuest diamond_pickaxe", "commands.give.success")
        self.sync()
        check(self.m.inventory[0] == (PICK, 1, b"\0\0"), "expected fresh held pickaxe")
        before = self.m.apples()
        state = self.m.blocks[pos]
        mined = self.m.mined()
        start = len(self.w.events)
        self.m.dig(pos)
        if not delayed:
            self.c.step(8)
        self.m.dig(pos, 2, success and not delayed)
        after_stop = len(self.m.events)
        self.c.step(36 if delayed else 2)
        self.result(pos, 0 if success else state, before + reward)
        cracks = [e[2] for e in self.w.events[start:] if e[:2] == ("crack", pos)]
        check(len(cracks) > 1 and cracks[-1] == 255 and 255 not in cracks[:-1],
              f"crack sequence {cracks}")
        if delayed and not success:
            updates = [e for e in self.m.events[after_stop:] if e[:2] == ("block", pos)]
            check(updates == [("block", pos, state)], f"delayed correction {updates}")
        check(self.m.mined() == mined + int(success), f"stone stat {self.m.stats}")
        damage = bytes([1, 0, 3, 1]) if success else bytes([0, 0])
        check(self.m.inventory[0] == (PICK, 1, damage), f"wear {self.m.inventory}")
        self.direct(pos, False, action=2)
        self.drop(COBBLESTONE, "cobblestone", success)
        self.c.run("clear DemoGuest", "commands.clear.success")
        self.mode("creative")
        check(not self.m.apples(), "clear did not sync")

    def native(self):
        p = INSIDE
        self.place(p)
        for mode in ("spectator", "adventure"):
            self.mode(mode)
            self.direct(p, False)
        self.mode("survival")
        self.direct(p, False)
        self.direct(p, False, action=1)
        self.direct(p, False, action=2)
        self.mode("creative")
        far = (12, 64, 1)
        self.place(far)
        self.direct(far, False)
        self.direct(p, True)
        self.direct(p, False)
        for delayed in (False, True):
            self.place(p)
            self.survival(p, True, delayed)
        print("PASS native", flush=True)

    def helper(self, denied):
        # Commands without console feedback are fenced by the following GT query.
        self.place(INSIDE)
        self.c.run("player Helper spawn at 1.5 64 3.5 facing 0 0", "Spawned Helper")
        for line in ("gamemode creative Helper", "player Helper look at 1.5 64.5 1.5",
                     "player Helper attack", "player Helper kill"):
            print(">", line)
            print(line, file=self.c.proc.stdin, flush=True)
            self.c.step(3)
        self.result(INSIDE, STONE if denied else 0, 0)

    def permission(self, value):
        self.c.run(f"plugin permission {self.m.uuid} demo.protection.bypass {value}",
                   f"PLUGIN OK permission {self.m.uuid}")

    def special(self):
        p = INSIDE
        for block in ('shulker_box{Items:[{Slot:0b,id:"minecraft:diamond",count:3}]}',
                      "decorated_pot", "beehive"):
            self.place(p, block)
            self.direct(p, False)
            self.c.expect(f"if block {coords(p)} {block.split('{')[0]}")
            if block.startswith("shulker"):
                self.c.expect('if data block 1 64 1 Items[{id:"minecraft:diamond",count:3}]')
            self.c.expect("unless entity " + ITEMS)
            # Use bypass for cleanup, with rewards disabled.
            self.permission("allow")
            self.direct(p, True)
            self.permission("clear")
            if block.startswith("shulker"):
                self.c.run("kill " + ITEMS, "commands.kill.success")
        self.c.run("setblock 1 63 1 dirt", "commands.setblock.success")
        self.place(p, "sunflower[half=lower]")
        self.place((1, 65, 1), "sunflower[half=upper]")
        self.mode("survival")
        self.direct(p, False)
        self.c.expect("if block 1 65 1 sunflower[half=upper]")
        self.c.expect("unless entity " + ITEMS)
        self.mode("creative")
        self.permission("allow")
        self.direct(p, True)
        self.permission("clear")

    def capacity(self, rewards):
        self.c.run("give DemoGuest stone 2304", "commands.give.success")
        self.sync()
        check(all(self.m.inventory[i][:2] == (STONE, 64) for i in range(36)), "not full")
        self.place(OUTSIDE)
        self.direct(OUTSIDE, True)
        self.c.expect("unless entity " + ITEMS)  # Creative consumes remainder.
        self.overflow(rewards, 0)
        print("PASS full inventory, rewards =", rewards)

    def overflow(self, rewards, existing):
        self.mode("survival")
        self.place(OUTSIDE, "dirt")
        self.m.dig(OUTSIDE)
        self.m.dig(OUTSIDE, 2)
        self.c.step(85)
        self.result(OUTSIDE, 0, existing)
        self.c.expect(("if" if rewards else "unless") +
                      " entity " + single_item("apple"))
        self.c.run("clear DemoGuest stone", "commands.clear.success")
        self.c.step(12)
        self.result(OUTSIDE, 0, existing + int(rewards))
        self.drop(DIRT, "dirt")
        if rewards:
            self.c.run("clear DemoGuest", "commands.clear.success")
        self.mode("creative")

    def last_space(self):
        # Each successful action grants exactly one apple. Use the last available
        # stack space, then force the next grant to overflow in survival.
        self.c.run("give DemoGuest stone 2240", "commands.give.success")
        self.c.run("give DemoGuest apple 63", "commands.give.success")
        self.sync()
        check(self.m.count(STONE) == 2240 and self.m.apples() == 63, "partial stack setup")
        self.place(OUTSIDE)
        self.direct(OUTSIDE, True, 1)
        check(self.m.apples() == 64 and self.m.count(STONE) == 2240, "last space not used")
        self.c.expect("unless entity " + ITEMS)
        self.overflow(True, 64)
        print("PASS last stack space and overflow, apples 63 -> 64 -> 65")

    def plugins(self, combo, folder):
        c = self.c
        p = INSIDE
        c.plugin("load", PROTECTION)
        c.run("protect minecraft:overworld 0 60 0 2 65 2", "Protected minecraft:overworld")
        self.sync()
        check("protect" in self.w.trees[-1] and "protect" not in self.m.trees[-1],
              "wrong protect visibility")
        self.special()
        c.plugin("load", REWARD)
        if combo:
            self.helper(True)
        else:
            self.place(p)
        self.direct(p, False)
        for delayed in (False, True):
            self.survival(p, False, delayed)
            self.place(OUTSIDE)
            self.survival(OUTSIDE, True, delayed, 1)
        self.capacity(True)
        self.last_space()
        self.permission("allow")
        config = folder / "plugin-data" / PROTECTION / "config.toml"
        original = config.read_text()
        config.write_text("schema = 1\nallow_bypass = false\n")
        c.plugin("reload-config", PROTECTION)
        self.direct(p, False)
        config.write_text("schema = 1\nallow_bypass = 5\n")
        c.run("plugin reload-config " + PROTECTION,
              "PLUGIN ERROR reload-config demo.protection.*config.toml:2", expect_error=True)
        self.direct(p, False)
        config.write_text(original)
        c.plugin("reload-config", PROTECTION)
        print("PASS config reload, invalid field retains prior denial")
        self.mode("spectator")
        self.direct(p, False)
        self.mode("creative")
        self.direct(p, True, 1)
        self.direct(p, False)
        self.permission("clear")
        self.place(p)
        self.direct(p, False)
        self.place(OUTSIDE)
        self.direct(OUTSIDE, True, 1)
        c.plugin("disable", PROTECTION)
        self.direct(p, True, 1)
        c.plugin("enable", PROTECTION)
        self.place(p)
        self.direct(p, False)
        c.plugin("disable", REWARD)
        self.place(OUTSIDE)
        self.direct(OUTSIDE, True)
        c.run("clear DemoGuest", "commands.clear.success")
        self.sync()
        check(not self.m.apples(), "leftover rewards")
        c.run("deop DemoAdmin", "Made DemoAdmin no longer a server operator")
        print("PASS protection, bypass, reward, disable/enable", flush=True)


def run(args, variant, binary):
    server = binary.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="tuff-pl046-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        env = {k: v for k, v in os.environ.items() if not k.startswith("TUFF_")}
        mods = json.loads(subprocess.check_output(
            [server, "--list-mods", "--json"], cwd=folder, env=env, text=True))
        ids = sorted(m["id"] for m in mods["mods"])
        expected = {"plain": [], "server": ["tuff.plugin_loader"],
                    "combo": ["tuff.carpet", "tuff.plugin_loader", "tuff.servux"]}
        print(variant, server, hashlib.sha256(server.read_bytes()).hexdigest(), ids, flush=True)
        check(ids == expected[variant], f"wrong mods for {variant}: {ids}")
        with arena(server, folder) as game:
            game.native()
            game.capacity(False)
            if variant == "combo":
                game.helper(False)
            if variant == "plain" or args.baseline_only:
                return
            for name, src in ((PROTECTION, args.protection), (REWARD, args.apple)):
                dest = folder / "plugins" / name
                shutil.copytree(src, dest)
                for file in sorted(dest.iterdir()):
                    if file.is_file():
                        print(name, file.name, hashlib.sha256(file.read_bytes()).hexdigest())
            game.plugins(variant == "combo", folder)
            uid = game.m.uuid
        with arena(server, folder, restart=True) as game:
            check(uid == game.m.uuid, "offline UUID changed")
            game.c.plugin("load", PROTECTION)
            game.c.plugin("load", REWARD)
            game.place(INSIDE, "dirt")
            game.direct(INSIDE, False)
            game.place(OUTSIDE)
            game.direct(OUTSIDE, True, 1)
            print("PASS reconnect and persisted region", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "eula", "plain", "combo", "protection", "apple"):
        parser.add_argument("--" + name, type=Path, required=name in ("server", "eula"))
    parser.add_argument("--baseline-only", action="store_true")
    args = parser.parse_args()
    if not args.baseline_only:
        for src in (args.protection, args.apple):
            if not src or not (src / "plugin.toml").is_file():
                parser.error("provide --protection and --apple package directories")
    for variant in ("plain", "server", "combo"):
        binary = getattr(args, variant)
        if binary:
            run(args, variant, binary)
    print("PASS PL-046", "native baseline only" if args.baseline_only else "TCP mining")


if __name__ == "__main__":
    main()
