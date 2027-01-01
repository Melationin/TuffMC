"""Real 775 event trace. Supply --server m2 --combined m2mx --apple apple_reward23
--eula /path/to/eula.txt. Redirect stdout to keep the console, wire and TSV rows.
"""
import argparse
from contextlib import ExitStack
from hashlib import sha256
import json
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from typing import NamedTuple

sys.dont_write_bytecode = True
from mining import INSIDE, OUTSIDE, Miner, REWARD, arena, check, vi

HERE = Path(__file__).resolve().parent
JOIN, LEAVE, BEFORE, AFTER, RESULT = range(1, 6)
DIM = "minecraft:overworld"


class Event(NamedTuple):
    kind: int
    version: int
    source: int
    cancelled: int
    readonly: int
    action: int
    actor: str
    x: int
    y: int
    z: int
    inserted: int
    overflow: int
    result: int
    dimension: str
    block: str


class Trace:
    def __init__(self, folder):
        self.path = folder / "events.tsv"
        self.seen = []
        self.actions = set()

    def take(self, kinds, wait=False):
        deadline = time.monotonic() + 10
        while True:
            lines = self.path.read_text().splitlines(keepends=True)
            if lines and not lines[-1].endswith("\n"):
                lines.pop()
            if not wait or len(lines) >= len(self.seen) + len(kinds) or time.monotonic() >= deadline:
                break
            time.sleep(0.02)
        check(lines[:len(self.seen)] == self.seen, "trace truncated")
        batch = []
        for line in lines[len(self.seen):]:
            print("EVENT", line, end="", flush=True)
            f = line.rstrip("\n").split("\t")
            e = Event(*map(int, f[:6]), f[6], *map(int, f[7:13]), *f[13:])
            check(e.version == 1 and e.source == 1, f"version/source {e}")
            check(all(map(int, e.actor.split(":")[:3])), f"invalid player handle {e}")
            if e.kind in (JOIN, LEAVE):
                check(e.readonly == 1 and not e.cancelled and not e.action and
                      e.dimension == DIM, f"lifecycle snapshot {e}")
            batch.append(e)
        self.seen = lines
        check([e.kind for e in batch] == kinds, f"expected {kinds}, got {batch}")
        return batch

    def mining(self, actor, pos, block, success, veto=False):
        batch = self.take([BEFORE, BEFORE] + ([AFTER, RESULT] if success else []))
        action = batch[0].action
        check(action and action not in self.actions, f"reused action {action}")
        self.actions.add(action)
        for i, e in enumerate(batch):
            check(e.actor == actor and e.action == action, f"wrong actor/action {e}")
            check(e.readonly == int(i != 0) and e.cancelled == int(i == 1 and veto),
                  f"listener order or cancellation {e}")
            if e.kind == RESULT:
                check((e.inserted, e.overflow, e.result) == (1, 0, 0), f"bad grant {e}")
            else:
                check((e.x, e.y, e.z) == pos and e.dimension == DIM and
                      e.block == "minecraft:" + block, f"wrong old block {e}")


def exercise(server, folder, combined):
    trace = Trace(folder)
    with arena(server, folder) as game:
        admin, guest = trace.take([JOIN, JOIN])
        check(admin.actor != guest.actor, "shared player handle")
        with ExitStack() as sockets:
            extra = Miner(sockets, game.m.sock.getpeername()[1], "TraceGuest")
            extra.fence()
            third, = trace.take([JOIN])
            check(third.actor not in (admin.actor, guest.actor), "duplicate live handle")
            extra.sock.shutdown(socket.SHUT_RDWR)
            left, = trace.take([LEAVE], wait=True)
            check(left.actor == third.actor, "disconnect actor mismatch")

        game.place(INSIDE)
        game.direct(INSIDE, False)
        trace.mining(guest.actor, INSIDE, "stone", False, veto=True)

        reward = 2 if combined else 1
        game.place(OUTSIDE)
        game.direct(OUTSIDE, True, reward)
        trace.mining(guest.actor, OUTSIDE, "stone", True)
        game.direct(OUTSIDE, False)  # Air must not allocate another action.
        trace.take([])

        state = game.place(OUTSIDE, "diamond_block")
        if combined:
            # The sample Mixin calls blockUpdate itself before returning false.
            # Miner.dig expects the ACK immediately after one update. Send
            # the same START packet but check both corrections before the ACK.
            m = game.m
            start = len(m.events)
            x, y, z = OUTSIDE
            m.sequence += 1
            m.event("send", m.sequence, 0, OUTSIDE)
            m.send(41, vi(0) + struct.pack(">QB", x << 38 | z << 12 | y, 1) + vi(m.sequence))
            m.fence()
            game.result(OUTSIDE, state, reward)
            replies = [e for e in m.events[start:] if e[0] == "ack" or e[:2] == ("block", OUTSIDE)]
            print("DIAMOND replies", replies)
            check(replies == [("block", OUTSIDE, state)] * 2 + [("ack", m.sequence)],
                  f"diamond corrections {replies}")
        else:
            game.direct(OUTSIDE, True, reward)
        trace.mining(guest.actor, OUTSIDE, "diamond_block", not combined)

        # A later success must not inherit a cancelled/injected action.
        game.place(OUTSIDE, "dirt")
        game.direct(OUTSIDE, True, reward)
        trace.mining(guest.actor, OUTSIDE, "dirt", True)
        print("APPLES", game.m.apples(), "actions", sorted(trace.actions))
        # Two legitimate removals during the same frozen game time must not
        # deduplicate each other, even though the player and plugin are identical.
        positions = (OUTSIDE, (4, 64, 1))
        for pos in positions:
            game.place(pos)
        frozen = game.c.clock()
        before = game.m.apples()
        for pos in positions:
            game.m.dig(pos, broken=True)
            game.c.run("plugin list", "PLUGIN count=2 active=2")
            game.sync()
            trace.mining(guest.actor, pos, "stone", True)
        check(game.c.clock() == frozen and game.m.apples() == before + 2 * reward,
              "two distinct same-GT successes lost or duplicated rewards")
        print("PASS two breaks at GT", frozen, "additional apples", 2 * reward)
    leaves = trace.take([LEAVE, LEAVE])
    check({e.actor for e in leaves} == {admin.actor, guest.actor}, "shutdown actors mismatch")


def run(args, server, combined, fixture):
    with tempfile.TemporaryDirectory(prefix="event-arena-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        mods = json.loads(subprocess.check_output([server, "--list-mods", "--json"], cwd=folder))
        ids = sorted(m["id"] for m in mods["mods"])
        expected = ["tuff.plugin_loader"]
        if combined:
            expected += ["example.apple", "example.protect_diamond", "tuff.carpet", "tuff.servux"]
        print(server, sha256(server.read_bytes()).hexdigest(), ids, flush=True)
        check(ids == sorted(expected), f"unexpected mods {ids}")
        package = folder / "plugins/test.events"
        package.mkdir(parents=True)
        shutil.copyfile(fixture, package / "fixture.so")
        (package / "plugin.toml").write_text("""[plugin]
schema = 1
id = "test.events"
version = "1.0.0"
abi_major = 1
min_abi_minor = 1
requires = ["player.lifecycle@1", "break.before@1", "break.after@1", "reward.apple@1"]
[library]
linux_x86_64 = "fixture.so"
""")
        shutil.copytree(args.apple, folder / "plugins" / REWARD)
        (folder / "plugins.enabled").write_text(f"test.events\n{REWARD}\n")
        try:
            exercise(server, folder, combined)
        except Exception:
            if (folder / "events.tsv").exists():
                print("FULL TRACE", (folder / "events.tsv").read_text(), flush=True)
            raise
        print("PASS TCP event trace", server, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "combined", "eula", "apple"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="event-build-") as tmp:
        fixture = Path(tmp) / "fixture.so"
        subprocess.run(["g++", "-std=c++20", "-shared", "-fPIC", "-fvisibility=hidden",
                        "-I", HERE.parent / "sdk/include", HERE / "event_fixture.cpp",
                        "-o", fixture], check=True)
        print("fixture", sha256(fixture.read_bytes()).hexdigest(), "apple",
              sha256((args.apple / "apple_reward.so").read_bytes()).hexdigest())
        for combined, server in enumerate((args.server, args.combined)):
            run(args, server.resolve(strict=True), bool(combined), fixture)


if __name__ == "__main__":
    main()
