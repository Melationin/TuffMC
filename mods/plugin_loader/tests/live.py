"""PL-030: hot-install Hello with two offline protocol 775 clients on a disposable server."""

import argparse
from collections import deque
from contextlib import contextmanager, ExitStack
import io
import os
from pathlib import Path
import queue
import re
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
import uuid


ROOTS = {"hello", "helloadd", "demo.hello:hello", "demo.hello:helloadd"}
TICK = "Hello tick"


def check(ok, detail):
    if not ok:
        raise RuntimeError(detail)


def vi(n):
    return bytes([n]) if n < 128 else bytes([128 | (n & 127)]) + vi(n >> 7)


def string(text):
    data = text.encode()
    return vi(len(data)) + data


def read(stream, n):
    data = stream.read(n)
    check(len(data) == n, "unexpected EOF")
    return data


def number(stream):
    result = 0
    for shift in range(0, 35, 7):
        b = read(stream, 1)[0]
        result |= (b & 127) << shift
        if b < 128:
            return result
    raise RuntimeError("invalid VarInt")


def text(stream):
    return read(stream, number(stream)).decode()


def roots(body):
    # wire.cpp encodes breadth first: root at 0, then all direct literal children.
    size = number(body)
    check(read(body, 1) == b"\0", "missing command root")
    ids = [number(body) for _ in range(number(body))]
    check(size > len(ids) and ids == list(range(1, len(ids) + 1)), "bad root references")
    names = []
    for _ in ids:
        flags = read(body, 1)[0]
        check(flags & 3 == 1, "expected literal under root")
        for _ in range(number(body)):
            number(body)
        if flags & 8:
            number(body)
        names.append(text(body))
    check("plugin" not in names, "console-only plugin command exposed to player")
    for name in ROOTS:
        check(names.count(name) <= 1, f"duplicate node {name}")
    return set(names)


def component(body):
    # TUFF sends anonymous TAG_String or a compound headed by text/translate.
    def utf():
        return read(body, int.from_bytes(read(body, 2), "big")).decode(errors="replace")

    tag = read(body, 1)
    if tag == b"\x08":
        return utf()
    if tag == b"\x0a" and read(body, 1) == b"\x08" and utf() in ("text", "translate"):
        return utf()
    return ""


class Player:
    def __init__(self, stack, port, name):
        self.name = name
        self.messages = []
        self.trees = []
        self.checked_trees = 0
        self.request = 0
        self.teleported = False
        self.sock = stack.enter_context(socket.create_connection(("127.0.0.1", port), 10))
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.stream = stack.enter_context(self.sock.makefile("rb"))
        self.send(0, vi(775) + string("localhost") + struct.pack(">H", port) + vi(2))
        self.send(0, string(name) + uuid.uuid5(uuid.NAMESPACE_DNS, name).bytes)
        kind, body = self.packet()
        check(kind == 2, f"{name}: expected uncompressed login, got {kind} {body.getvalue()[:100]}")
        self.uuid = uuid.UUID(bytes=read(body, 16))
        self.send(3)
        while True:
            kind, body = self.packet()
            if kind == 14:
                self.send(7, vi(0))
            elif kind == 4:
                self.send(4, body.read())
            elif kind == 2:
                raise RuntimeError(f"{name}: configuration disconnect {body.read(120)}")
            elif kind == 3:
                self.send(3)
                break
        self.until(lambda: self.teleported and self.trees, "position and command tree")

    def send(self, kind, payload=b""):
        packet = vi(kind) + payload
        self.sock.sendall(vi(len(packet)) + packet)

    def packet(self):
        body = io.BytesIO(read(self.stream, number(self.stream)))
        return number(body), body

    def until(self, done, label):
        deadline = time.monotonic() + 12
        while not done():
            check(time.monotonic() < deadline, f"{self.name}: waiting for {label}")
            kind, body = self.packet()
            if kind == 72:
                self.send(0, vi(number(body)))
                self.teleported = True
            elif kind == 44:
                self.send(28, body.read())
            elif kind == 11:
                self.send(11, struct.pack(">f", 16.0))
            elif kind == 32:
                raise RuntimeError(f"{self.name} disconnected: {body.read(120)}")
            elif kind == 16:
                self.trees.append(roots(body))
            elif kind == 121:
                self.messages.append(component(body))
            elif kind == 15:
                check(number(body) == self.request, f"{self.name}: stale suggestion reply")
                start, length = number(body), number(body)
                values = []
                for _ in range(number(body)):
                    values.append(text(body))
                    check(read(body, 1) == b"\0", "unexpected suggestion tooltip")
                self.reply = start, length, values

    def suggest(self, prefix, expected):
        # A matching request ID also fences earlier command responses on this TCP stream.
        self.request += 1
        self.reply = None
        self.send(15, vi(self.request) + string("/" + prefix))
        self.until(lambda: self.reply is not None, "/" + prefix)
        start, length, values = self.reply
        check(sorted(values) == sorted(expected) and
              (not values or (start, length) == (1, len(prefix))),
              f"{self.name} /{prefix}: {self.reply}, expected {expected}")

    def visible(self, allowed, changed=False):
        expected = ROOTS if allowed else set()
        if changed:
            self.until(lambda: self.trees[-1] & ROOTS == expected, f"tree {expected}")
        self.suggest("hell", {"hello", "helloadd"} if allowed else set())
        self.suggest("demo.hello:hell", expected - {"hello", "helloadd"})
        # Inspect intervening snapshots too, so a later correction cannot hide a leak.
        snapshots = self.trees[self.checked_trees:] or self.trees[-1:]
        for tree in snapshots:
            actual = tree & ROOTS
            check(actual == expected, f"{self.name}: tree {actual}, expected {expected}")
        self.checked_trees = len(self.trees)

    def commands(self, cases, denied=False):
        start = len(self.messages)
        for line in cases:
            self.send(7, string(line))
        self.suggest("plugi", set())
        replies = self.messages[start:]
        if denied:
            check(len(replies) == len(cases) and all(
                re.search(r"unknown|incomplete|permission|denied|not allowed|not permitted", m, re.I)
                for m in replies), f"{self.name}: expected rejection for {cases}, got {replies}")
        else:
            check(replies == list(cases.values()), f"{self.name}: {cases} got {replies}")


class Console:
    def __init__(self, proc):
        self.proc = proc
        self.lines = queue.Queue()
        self.tail = deque(maxlen=20)
        self.ticks = 0

        def reader():
            for line in proc.stdout:
                self.lines.put(line.rstrip())
            self.lines.put(None)

        self.reader = threading.Thread(target=reader, daemon=True)
        self.reader.start()

    def run(self, command, pattern, timeout=15, expect_error=False):
        if command:
            print(command, file=self.proc.stdin, flush=True)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                line = self.lines.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty:
                break
            if line is None:
                break
            self.tail.append(line)
            if TICK in line:
                self.ticks += 1
            if ("PLUGIN ERROR " in line and not expect_error) or "[FAIL]" in line or "Unknown or incomplete command:" in line:
                raise RuntimeError(line)
            match = re.search(pattern, line)
            if match:
                return match
        raise RuntimeError(f"{command}: expected {pattern}, exit={self.proc.poll()}")

    def manage(self, verb):
        self.run(f"plugin {verb} demo.hello", rf"PLUGIN OK {verb} demo\.hello$")
        state = "disabled" if verb == "disable" else "active"
        self.run("plugin list", rf"PLUGIN demo\.hello 1\.0\.0 {state}$")

    def clock(self):
        return int(self.run("time query gametime", r"The game time is (\d+) tick").group(1))

    def step(self, n):
        target = self.clock() + n
        self.run(f"tick step {n}", rf"Stepping {n} tick")
        deadline = time.monotonic() + 12
        while True:
            actual = self.clock()
            if actual == target:
                return
            check(actual < target and time.monotonic() < deadline, f"GT {actual}, expected {target}")
            time.sleep(0.01)


@contextmanager
def session(server, folder):
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    (folder / "server.properties").write_text(f"""server-ip=127.0.0.1
server-port={port}
online-mode=false
pause-when-empty-seconds=0
network-compression-threshold=-1
view-distance=3
simulation-distance=3
allow-flight=true
gamemode=creative
level-seed=314159
generate-structures=false
level-type=minecraft:flat
generator-settings={{"layers":[{{"block":"minecraft:stone","height":64}}],"biome":"minecraft:plains"}}
""", encoding="ascii")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith("TUFF_") or k in ("TUFF_ASSETS_DIR", "TUFF_PATHS_ASSETS")}
    with subprocess.Popen([server, "--nogui"], cwd=folder, env=env,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, encoding="utf-8", errors="replace") as proc, ExitStack() as stack:
        console = Console(proc)
        try:
            console.run(None, r"Done \(", 120)
            console.run("tick freeze", "The game is frozen")
            console.run("tick rate 100", "Set the target tick rate")
            admin = Player(stack, port, "DemoAdmin")
            guest = Player(stack, port, "DemoGuest")
            for player in (admin, guest):
                player.visible(False)
                player.commands(["plugin list", "hello"], denied=True)
            console.run("op DemoAdmin", "Made DemoAdmin a server operator")
            admin.until(lambda: "tick" in admin.trees[-1], "op tree")
            admin.visible(False)
            admin.commands(["plugin list"], denied=True)
            yield console, admin, guest
            print("stop", file=proc.stdin, flush=True)
            if proc.wait(timeout=60) != 0:
                console.reader.join(timeout=3)
                while not console.lines.empty():
                    line = console.lines.get_nowait()
                    if line is not None:
                        print(line, flush=True)
                raise RuntimeError(f"unclean shutdown {proc.returncode}")
        except Exception:
            print("\n".join(console.tail), flush=True)
            raise
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            console.reader.join(timeout=3)


CASES = {"hello Test": "Hello Test online=2", "hello": "Hello world online=2",
         "helloadd 41": "Sum 42", "demo.hello:hello Test": "Hello Test online=2",
         "demo.hello:helloadd 41": "Sum 42"}


def exercise(console, admin, guest, cycles):
    expected_ticks = 0

    def timer(n, count):
        nonlocal expected_ticks
        console.step(n)
        expected_ticks += count
        for player in (admin, guest):
            player.suggest("plugi", set())
            actual = player.messages.count(TICK)
            check(actual == expected_ticks, f"{player.name}: {actual} ticks, expected {expected_ticks}")
        check(console.ticks == expected_ticks, f"log ticks {console.ticks}, expected {expected_ticks}")

    frozen = console.clock()
    console.manage("load")
    admin.visible(True, changed=True)
    guest.visible(False)
    admin.commands(CASES)
    guest.commands(CASES, denied=True)
    admin.commands({"helloadd invalid": "Invalid plugin argument at byte 9"})
    console.run("hello from console", "Hello from console online=2")
    for player in (admin, guest):
        player.commands(["plugin list", "plugin disable demo.hello"], denied=True)
    admin.send(7, string("execute run plugin disable demo.hello"))
    admin.suggest("plugi", set())
    console.run("plugin list", "PLUGIN count=1 active=1 tasks=1")
    for player, action, visible in [(admin, "deny", False), (admin, "clear", True),
                                    (guest, "allow", True), (guest, "clear", False)]:
        console.run(f"plugin permission {player.uuid} demo.hello.greet {action}",
                    f"PLUGIN OK permission {player.uuid}")
        player.visible(visible, changed=True)
        player.commands(CASES, denied=not visible)
    console.run("deop DemoAdmin", "Made DemoAdmin no longer a server operator")
    admin.visible(False, changed=True)
    admin.commands(CASES, denied=True)
    console.run("op DemoAdmin", "Made DemoAdmin a server operator")
    admin.visible(True, changed=True)
    admin.commands(CASES)
    check(console.clock() == frozen, "simulation advanced during frozen install")
    timer(19, 0)
    timer(1, 1)
    timer(20, 1)

    for cycle in range(1, cycles + 1):
        try:
            console.manage("disable")
            admin.visible(False, changed=True)
            guest.visible(False)
            admin.commands(CASES, denied=True)
            timer(20, 0)
            console.manage("enable")
            admin.visible(True, changed=True)
            guest.visible(False)
            admin.commands(CASES)
            guest.commands(CASES, denied=True)
            timer(20, 1)
        except Exception as exc:
            raise RuntimeError(f"cycle {cycle}/{cycles}: {exc}") from exc
        if cycle % 10 == 0 or cycle == cycles:
            print(f"cycles {cycle}/{cycles}, Hello tick per client and log={expected_ticks}", flush=True)

    console.run("deop DemoAdmin", "Made DemoAdmin no longer a server operator")
    admin.visible(False, changed=True)
    guest.visible(False)
    # Only the explicit UUID grant above permits one full batch of replies.
    replies = [m for m in guest.messages if m.startswith(("Hello ", "Sum ")) and m != TICK]
    check(replies == list(CASES.values()), f"unexpected guest command replies: {replies}")
    check(console.clock() == frozen + 40 * (cycles + 1), "unexpected simulation step count")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "eula", "hello"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--cycles", type=int, default=100)
    args = parser.parse_args()
    if args.cycles < 1:
        parser.error("--cycles must be positive")
    server = args.server.resolve(strict=True)
    for name in ("plugin.toml", "hello.so"):
        check((args.hello / name).is_file(), f"missing {name} in {args.hello}")
    with tempfile.TemporaryDirectory(prefix="tuff-live-") as tmp:
        folder = Path(tmp).resolve()
        shutil.copyfile(args.eula, folder / "eula.txt")
        with session(server, folder) as players:
            shutil.copytree(args.hello, folder / "plugins" / ".staging")
            (folder / "plugins" / ".staging").rename(folder / "plugins" / "demo.hello")
            exercise(*players, args.cycles)
        # No startup allowlist: the package stays on disk and must load afresh.
        with session(server, folder) as players:
            exercise(*players, 0)
    print(f"PASS PL-030: two clients, {args.cycles} disable/enable cycles, restart and clean stop")


if __name__ == "__main__":
    main()
