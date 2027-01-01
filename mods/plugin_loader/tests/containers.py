"""Exercise loaded storage via a dynamic plugin, real hopper/comparator and a TCP viewer."""
import argparse
import io
from pathlib import Path
import shutil
import struct
import tempfile
from interaction import install
from live import check, number, session, vi


def exercise(console, admin):
    console.run("tp DemoAdmin 4.5 64 4.5", "commands.teleport.success")
    console.step(4)
    admin.suggest("plugi", set())  # acknowledge teleport before block use
    admin.commands({"storageprobe setup": "containers-ok"})
    console.step(12)  # let the empty hopper sleep
    admin.suggest("plugi", set())  # consume the OP tick-step notification
    admin.commands({"storageprobe write": "containers-ok"})
    console.step(4)  # comparator delay, less than the next transfer cooldown
    packets = []
    packet = admin.packet

    def capture():
        kind, body = packet()
        if kind in (18, 59):
            packets.append((kind, io.BytesIO(body.getvalue()[body.tell():])))
        return kind, body

    admin.packet = capture
    admin.send(66, vi(0) + struct.pack(">QBfff??", 4 << 38 | 6 << 12 | 64,
                                      1, 0.5, 1.0, 0.5, False, False) + vi(1))
    admin.suggest("plugi", set())
    windows = [number(b) for k, b in packets if k == 59]
    check(len(windows) == 1, ("missing double chest", windows))
    content = [b for k, b in packets if k == 18 and number(b) == windows[0]]
    check(bool(content), "missing opened inventory packet")
    body = content[-1]
    previous = number(body)
    check(number(body) == 90 and body.read(4) == bytes([17, 1, 0, 0]) and
          body.read(52) == bytes(52) and number(body) == 17, "wrong double chest slots")
    packets.clear()
    admin.commands({"storageprobe verify": "containers-ok"})
    console.step(2)
    admin.suggest("plugi", set())
    updates = [b for k, b in packets if k == 18 and number(b) == windows[0]]
    check(bool(updates), "missing storage update for existing viewer")
    body = updates[-1]
    check(number(body) > previous and number(body) == 90 and
          body.read(4) == bytes([17, 1, 0, 0]) and body.read(53) == bytes(53),
          "viewer did not see cleared second half")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("server", "eula"):
        parser.add_argument("--" + arg, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-containers-") as tmp:
        root = Path(tmp)
        shutil.copyfile(args.eula, root / "eula.txt")
        install(root, "test.containers", Path(__file__).with_suffix(".cpp").read_text())
        with session(args.server.resolve(), root) as (console, admin, _guest):
            exercise(console, admin)
            console.run("deop DemoAdmin", "no longer a server operator")
        # First process stops with the double chest open. Read the same
        # ticketed world with new handles, after the hopper may have run.
        with session(args.server.resolve(), root) as (console, admin, _guest):
            console.run("tp DemoAdmin 4.5 64 4.5", "commands.teleport.success")
            console.step(4)
            admin.suggest("plugi", set())
            admin.commands({"storageprobe reload": "containers-ok"})
    print("PASS loaded storage, stale snapshots, components, comparator, hopper and double chest TCP")
