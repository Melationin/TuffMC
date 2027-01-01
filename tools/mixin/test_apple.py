"""Offline protocol 775 smoke test. All writes go to a disposable local server."""
import argparse
import hashlib
import io
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
import uuid


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def vi(value):
    return bytes([value]) if value < 128 else bytes([128 | (value & 127)]) + vi(value >> 7)


def string(text):
    data = text.encode()
    return vi(len(data)) + data


def number(reader):
    value = 0
    for n in range(5):
        data = reader.read(1)
        require(data, "unexpected EOF")
        value |= (data[0] & 127) << (7 * n)
        if data[0] < 128:
            return value
    raise RuntimeError("invalid VarInt")


class Client:
    def __init__(self, port, name, apple):
        self.name = name
        self.apple = apple
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=6)
        self.file = self.socket.makefile("rb", buffering=0)
        self.inventory = {}
        self.acks = set()
        self.blocks = {}
        self.teleports = 0
        self.send(0, vi(775) + string("localhost") + struct.pack(">H", port) + vi(2))
        self.send(0, string(name) + uuid.uuid4().bytes)
        kind, _ = self.packet()
        require(kind == 2, f"expected uncompressed login, got {kind}")
        self.send(3)
        while True:
            kind, payload = self.packet()
            if kind == 14:
                self.send(7, vi(0))
            elif kind == 3:
                self.send(3)
                break
            elif kind == 4:
                self.send(4, payload.read())
            elif kind == 2:
                raise RuntimeError("configuration disconnect")
        self.pump(0.6)
        require(self.teleports, "no initial position")

    def close(self):
        self.file.close()
        self.socket.close()

    def packet(self):
        size = number(self.file)
        data = bytearray()
        while len(data) < size:
            chunk = self.file.read(size - len(data))
            require(chunk, "unexpected EOF inside packet")
            data.extend(chunk)
        body = io.BytesIO(data)
        return number(body), body

    def send(self, kind, payload=b""):
        body = vi(kind) + payload
        self.socket.sendall(vi(len(body)) + body)

    def pump(self, duration):
        # Unbuffered reads keep select() aware of queued acknowledgements.
        until = time.monotonic() + duration
        while time.monotonic() < until:
            if not select.select([self.socket], [], [], 0.03)[0]:
                continue
            kind, body = self.packet()
            if kind == 72:
                self.teleports += 1
                self.send(0, vi(number(body)))
            elif kind == 44:
                self.send(28, body.read())
            elif kind == 11:
                self.send(11, struct.pack(">f", 16.0))
            elif kind == 32:
                raise RuntimeError(f"{self.name} disconnected: {body.read()[:120]}")
            elif kind == 108:
                slot, count = number(body), number(body)
                item = number(body) if count else -1
                self.inventory[slot] = (item, count)
                if item == self.apple:
                    print("set_player_inventory", self.name, slot, "apple", count)
            elif kind == 4:
                self.acks.add(number(body))
            elif kind == 8:
                pos = int.from_bytes(body.read(8), "big")
                self.blocks[pos] = number(body)

    def apples(self):
        return sum(n for item, n in self.inventory.values() if item == self.apple)

    def action(self, seq, action=0, x=6):
        pos = (x << 38) | (5 << 12) | 64
        self.blocks.pop(pos, None)
        self.send(41, vi(action) + struct.pack(">QB", pos, 1) + vi(seq))
        deadline = time.monotonic() + 5
        while seq not in self.acks and time.monotonic() < deadline:
            self.pump(0.10)
        require(seq in self.acks, f"no ack for {seq}")
        self.pump(0.15)
        print("action", seq, "state", self.blocks.get(pos), "apples", self.apples())
        return self.blocks.get(pos)


def exercise(cmd, port, apple, expected, protect_diamond, carpet):
    cmd("forceload add 0 0 15 15")
    # Keep the arena open even with a non-void world template.
    cmd("fill 0 62 0 15 70 15 stone")
    cmd("fill 1 64 1 14 69 14 air")
    cmd("setworldspawn 5 64 3")
    miner = Client(port, "Miner", apple)
    watcher = Client(port, "Watcher", apple)
    try:
        cmd("tp Miner 5.5 64 3.5")
        cmd("tp Watcher 3.5 64 3.5")
        cmd("gamemode creative Miner")
        miner.pump(0.4)
        watcher.pump(0.2)
        require(miner.apples() == watcher.apples() == 0, "unexpected initial inventory")
        cmd("setblock 6 64 5 stone")
        require(miner.action(1) == 0 and miner.apples() == expected, "creative break")
        require(miner.action(2) == 0 and miner.apples() == expected, "repeated break on air")
        cmd("setblock 6 64 5 stone")
        cmd("gamemode spectator Miner")
        require(miner.action(3) == 1 and miner.apples() == expected, "spectator attempt")
        cmd("gamemode survival Miner")
        require(miner.action(4) == 1 and miner.action(5, 1) == 1, "aborted block changed")
        require(miner.apples() == expected, "aborted survival break")
        cmd("setblock 6 64 5 dirt")
        require(miner.action(6) not in (0, None), "dirt gone before finish")
        miner.pump(3.8)
        require(miner.action(7, 2) == 0 and miner.apples() == 2 * expected, "survival break")
        watcher.pump(0.2)
        require(not watcher.apples(), "reward leaked to another player")
        print("PASS creative, air, spectator, abort, survival and observer")
        cmd("gamemode creative Miner")
        cmd("kill @e[type=minecraft:item]")
        cmd("clear Miner")
        cmd("give Miner minecraft:stone 2304")
        cmd("tp Watcher 5.5 64 3.5")
        watcher.pump(0.35)
        miner.pump(0.25)
        require(all(miner.inventory.get(i, (0, 0))[1] == 64 for i in range(36)), "not full")
        cmd("setblock 6 64 5 stone")
        require(miner.action(8) == 0 and not miner.apples(), "overflow reward bypassed capacity")
        watcher.pump(0.7)
        require(not watcher.apples(), "observer picked up reserved apple")
        # Creative pickup consumes overflow. Exercise owner-only recovery in
        # survival, where a full inventory actually rejects the reward.
        cmd("gamemode survival Miner")
        cmd("setblock 6 64 5 dirt")
        # The arena has a solid floor. This client never sends movement, so
        # report ground contact before this short mining window. Otherwise
        # airborne mining takes five times as long (775 move_player_status_only).
        miner.send(33, b"\x01")
        require(miner.action(9) not in (0, None), "full survival start")
        miner.pump(1.5)
        require(miner.action(10, 2) == 0 and not miner.apples(), "full survival break")
        watcher.pump(0.5)
        require(not watcher.apples(), "observer took the survival reward")
        cmd("clear Miner minecraft:stone")
        # Keep the owner at the reward even if the two overlapping players moved.
        cmd("tp Miner 5.5 64 3.5")
        miner.pump(0.9)
        watcher.pump(0.2)
        require(miner.apples() == expected and not watcher.apples(), "overflow recovery")
        print("PASS full inventory, owner-only recovery")
        cmd("clear Miner")
        cmd("gamemode creative Miner")
        cmd("give Miner minecraft:diamond_sword")
        cmd("setblock 6 64 5 stone")
        require(miner.action(11) == 1 and not miner.apples(), "creative sword restriction")
        print("PASS creative sword denied")
        if protect_diamond:
            cmd("clear Miner")
            cmd("setblock 6 64 5 diamond_block")
            require(miner.action(12) not in (0, None) and not miner.apples(), "diamond protection")
            cmd("setblock 6 64 5 stone")
            require(miner.action(13) == 0 and miner.apples() == expected, "after protection")
            print("PASS protected diamond, normal mining resumed")
            if carpet:
                cmd("clear Miner")
                cmd("gamemode spectator Miner")
                cmd("tp Miner 4.5 64 3.5")
                cmd("tp Watcher 2.5 64 3.5")
                cmd("player Helper spawn at 6.5 64 3.5 facing 0 0")
                cmd("player Helper look at 6.5 64.5 5.5")
                cmd("setblock 6 64 5 diamond_block")
                cmd("player Helper attack")
                require(miner.action(14) not in (0, None), "bot bypassed diamond protection")
                cmd("player Helper stop")
                cmd("setblock 6 64 5 stone")
                # Carpet retains the five-attempt creative hit delay across
                # stop, even when another Mod cancels the first break.
                for _ in range(6):
                    cmd("player Helper attack")
                require(miner.action(15) == 0, "bot failed to mine stone")
                cmd("player Helper dropStack all")
                cmd("player Helper kill")
                cmd("tp Miner 6.5 64 5.5")
                cmd("gamemode survival Miner")
                miner.pump(1.5)
                require(miner.apples() == 1, "expected one apple from bot")
                print("PASS fake player protection and mining reward")
    finally:
        miner.close()
        watcher.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "assets", "eula"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--world", type=Path, help="optional clean template copied before launch")
    parser.add_argument("--vanilla", action="store_true", help="test a TUFF build with no Mods")
    parser.add_argument("--protect-diamond", action="store_true")
    parser.add_argument("--carpet", action="store_true", help="also exercise the Carpet fake player")
    args = parser.parse_args()
    if args.carpet and (args.vanilla or not args.protect_diamond):
        parser.error("--carpet requires both mining examples and --protect-diamond")
    items = (args.assets / "protocol775/items.tsv").read_text().splitlines()
    apple = next(int(line.split()[0]) for line in items if line.endswith("\tminecraft:apple"))
    with tempfile.TemporaryDirectory(prefix="tuff-apple-") as name:
        folder = Path(name)
        shutil.copyfile(args.eula, folder / "eula.txt")
        if args.world:
            shutil.copytree(args.world, folder / "world")
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        (folder / "server.properties").write_text(f"""server-ip=127.0.0.1
server-port={port}
online-mode=false
network-compression-threshold=-1
view-distance=3
simulation-distance=3
spawn-protection=0
allow-flight=true
generate-structures=false
level-seed=314159
level-type=minecraft:flat
generator-settings={{"layers":[{{"block":"minecraft:air","height":1}}],"biome":"minecraft:the_void"}}
""")
        process = subprocess.Popen([args.server.resolve(), "--nogui", "--assets", args.assets.resolve()],
                                   cwd=folder, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True, errors="replace")
        ready = threading.Event()

        def reader():
            for line in process.stdout:
                print(line.rstrip())
                if "SERVER_READY" in line or "Done (" in line or "READY " in line:
                    ready.set()
            ready.set()

        def command(text):
            print(">", text)
            process.stdin.write(text + "\n")
            process.stdin.flush()
            time.sleep(0.22)

        threading.Thread(target=reader, daemon=True).start()
        try:
            require(ready.wait(60) and process.poll() is None, "server did not start")
            binary = Path(f"/proc/{process.pid}/exe")
            require(binary.samefile(args.server), "unexpected executable")
            print("server SHA256", hashlib.sha256(binary.read_bytes()).hexdigest())
            exercise(command, port, apple, 0 if args.vanilla else 1, args.protect_diamond, args.carpet)
        finally:
            if process.poll() is None:
                command("stop")
                try:
                    process.wait(timeout=25)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            require(process.returncode == 0, "unclean shutdown")


if __name__ == "__main__":
    main()
