"""Servux play protocol 775 integration. Launches an isolated local server."""
import argparse
import gzip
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


def vi(n):
    n &= 0xffffffff
    return bytes([n]) if n < 128 else bytes([128 | (n & 127)]) + vi(n >> 7)


def string(text):
    data = text.encode()
    return vi(len(data)) + data


def number(reader):
    value = 0
    for n in range(5):
        b = reader.read(1)[0]
        value |= (b & 127) << (7 * n)
        if b < 128:
            return value
    raise ValueError("VarInt")


def utf(text):
    return struct.pack(">H", len(text)) + text.encode()


def integer(key, n):
    return b"\x03" + utf(key) + struct.pack(">i", n)


def compound(fields=b"", modern=False):
    if not modern:
        return b"\x0a" + fields + b"\0"
    blob = gzip.compress(b"\x0a\0\0" + fields + b"\0")
    return struct.pack(">I", len(blob)) + blob


def decode(blob, modern):
    if not modern:
        assert blob[:1] == b"\x0a"
        return blob
    assert struct.unpack(">I", blob[:4])[0] == len(blob) - 4
    raw = gzip.decompress(blob[4:])
    assert raw[:3] == b"\x0a\0\0"
    return raw


class Client:
    def __init__(self, port, register_projection=False):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=8)
        self.file = self.sock.makefile("rb", buffering=0)
        self.replies = []
        self.chat = []
        self.entities = []
        self.blocks = {}
        self.send(0, vi(775) + string("localhost") + struct.pack(">H", port) + vi(2))
        self.send(0, string("Tester") + uuid.uuid4().bytes)
        assert self.packet()[0] == 2
        self.send(3)
        if register_projection:
            self.send(2, string("minecraft:register") + b"other:test\0servux:litematics")
        while True:
            kind, body = self.packet()
            if kind == 14:
                self.send(7, vi(0))
            elif kind == 3:
                self.send(3)
                break
            elif kind == 4:
                self.send(4, body.read())
            elif kind == 2:
                raise RuntimeError("configuration disconnect")
        self.pump(0.7)

    def packet(self):
        size = number(self.file)
        data = bytearray()
        while len(data) < size:
            chunk = self.file.read(size - len(data))
            if not chunk:
                raise EOFError()
            data.extend(chunk)
        body = io.BytesIO(data)
        return number(body), body

    def send(self, kind, payload=b""):
        body = vi(kind) + payload
        self.sock.sendall(vi(len(body)) + body)

    def pump(self, duration=0.22):
        until = time.monotonic() + duration
        while time.monotonic() < until:
            if not select.select([self.sock], [], [], 0.02)[0]:
                continue
            kind, body = self.packet()
            if kind == 72:
                self.send(0, vi(number(body)))
            elif kind == 44:
                self.send(28, body.read())
            elif kind == 11:
                self.send(11, struct.pack(">f", 16.0))
            elif kind == 32:
                raise RuntimeError(f"disconnected: {body.read()[:120]}")
            elif kind == 24:
                channel = body.read(number(body)).decode()
                self.replies.append((channel, body.read()))
            elif kind == 8:
                pos = int.from_bytes(body.read(8), "big")
                self.blocks[pos] = number(body)
            elif kind == 121:
                self.chat.append(body.read())
            elif kind == 1:
                eid = number(body)
                body.read(16)
                if number(body) == 85:  # protocol775/entities.tsv minecraft:minecart
                    self.entities.append(eid)

    def payload(self, channel, kind, data):
        self.send(22, string("servux:" + channel) + vi(kind) + data)

    def get(self, channel, kind):
        return [data[1:] for key, data in self.replies
                if key == "servux:" + channel and data[:1] == vi(kind)]

    def switch(self, mode):
        self.chat.clear()
        self.send(7, string("servux protocol " + mode))
        self.pump()
        assert any(("protocol = " + mode).encode() in line for line in self.chat), self.chat
        self.replies.clear()



def text(key, value):
    return b"\x08" + utf(key) + utf(value)


def obj(key, fields):
    return b"\x0a" + utf(key) + fields + b"\0"


def objects(key, *entries):
    return b"\x09" + utf(key) + b"\x0a" + struct.pack(">I", len(entries)) + b"".join(
        v + b"\0" for v in entries)


def xyz(x, y, z):
    return integer("x", x) + integer("y", y) + integer("z", z)


def point(key, x, y, z):
    return b"\x0b" + utf(key) + struct.pack(">iiii", 3, x, y, z)


def state(name, **props):
    return text("Name", "minecraft:" + name) + obj(
        "Properties", b"".join(text(k, v) for k, v in props.items()))


def upload(cli, body, modern, split=32762):
    raw = (b"" if modern else vi(-1)) + compound(body, modern)
    for i in range(0, len(raw), split):
        cli.payload("litematics", 13, (vi(len(raw)) if not i else b"") + raw[i:i+split])


def schematic(origin, invalid=False, extra=b""):
    # Negative X size, mirror X then rotate clockwise. The resulting
    # observer points east, with a full chest two blocks to its south.
    tile = (text("id", "minecraft:chest") + xyz(0, 0, 0) +
            objects("Items", b"\x01" + utf("Slot") + b"\0" +
                    text("id", "minecraft:diamond") + integer("count", 17)))
    tick = (text("Block", "minecraft:observer") + xyz(2, 0, 0) +
            integer("Time", 400) + integer("Priority", -1))
    cart = (text("id", "minecraft:minecart") + b"\x09" + utf("Pos") +
            struct.pack(">BIddd", 6, 3, -0.5, 1.0, 0.5))
    def packed(word):
        return b"\x0c" + utf("BlockStates") + struct.pack(">IQ", 1, word)
    a = (obj("Position", xyz(0, 0, 0)) + obj("Size", xyz(-3, 2, 1)) +
         objects("BlockStatePalette", state("air"), state("chest"), state("stone"),
                 state("observer", facing="north")) + packed(1 | 2 << 2 | 3 << 4) +
         objects("TileEntities", tile) + objects("PendingBlockTicks", tick) +
         objects("Entities", cart + objects("Passengers", cart)))
    b = (obj("Position", xyz(3, 0, 0)) + obj("Size", xyz(1, 1, 1)) +
         objects("BlockStatePalette", state("air"), state("gold_block")) +
         packed(2 if invalid else 1))
    regions = obj("a", a) + obj("b", b)
    data = (integer("Version", 7) + integer("SubVersion", 1) +
            integer("MinecraftDataVersion", 4786) + obj("Regions", regions))
    return (text("Task", "LitematicaPaste") + obj("Schematics", data) +
            obj("SubRegions", obj("a", point("Pos", 0, 0, 0)) +
                obj("b", point("Pos", -3, 0, 0))) +
            point("Origin", origin, 64, 8) + integer("Rotation", 1) +
            integer("Mirror", 2) + text("ReplaceMode", "all") + extra)


def task_tests(cmd, cli):
    def expect(msg, wait=0.5):
        cli.pump(wait)
        assert any(msg in m for m in cli.chat), (msg, cli.chat[-5:])
        cli.chat.clear()

    def verify(block):
        cli.send(7, string("execute if block " + block + " run servux status"))
        expect(b"protocol =", 0.18)

    cmd("fill 8 63 8 12 63 12 stone")
    cmd("fill 8 64 8 12 66 12 air")
    for modern, x in [(False, 9), (True, 11)]:
        cli.switch("modern" if modern else "legacy")
        cli.payload("litematics", 2, compound(integer("version", 2) if modern else
                                             text("version", "litematica-fabric-26.1-test")))
        cli.pump()
        cli.chat.clear()
        upload(cli, schematic(x), modern, split=67)
        expect(b"completed blocks=4 entities=2 removed=0 ticks=1")
        verify(f"{x} 64 8 minecraft:observer[facing=east]")
        verify(f"{x} 64 11 minecraft:gold_block")
        pos = struct.pack(">Q", (x << 38) | (10 << 12) | 64)
        cli.payload("litematics", 3, (b"" if modern else vi(-1)) + pos)
        cli.pump()
        chest = cli.get("litematics", 5)[-1]
        assert chest[:8] == pos
        tag = decode(chest[8:], modern)
        assert b"minecraft:diamond" in tag and integer("count", 17) in tag
        if modern:
            assert b"InfoHudComplete\x01" in decode(cli.get("litematics", 16)[-1], True)
        print("PASS paste", "modern" if modern else "legacy", "inventory, orientation, ticks, passengers")

    # Recover after PLAY registration, without a client metadata request.
    cli.replies.clear()
    cli.send(22, string("minecraft:unregister") + b"servux:litematics")
    cli.send(22, string("minecraft:register") + b"servux:litematics\0test:dummy")
    cli.pump(1.5)
    assert len(cli.get("litematics", 1)) == 1
    cli.chat.clear()
    # Mirror a north-facing chest across X. The menu keeps its slot order.
    def half(x, item):
        return (text("id", "minecraft:chest") + xyz(x, 0, 0) +
                objects("Items", b"\x01" + utf("Slot") + b"\0" +
                        text("id", "minecraft:" + item) + integer("count", 1)))
    region = (obj("Size", xyz(2, 1, 1)) +
              objects("BlockStatePalette", state("air"), state("chest", type="left"),
                      state("chest", type="right")) +
              b"\x0c" + utf("BlockStates") + struct.pack(">IQ", 1, 9) +
              objects("TileEntities", half(0, "diamond"), half(1, "stick")))
    data = integer("Version", 7) + integer("SubVersion", 1) + obj("Regions", obj("c", region))
    upload(cli, text("Task", "LitematicaPaste") + obj("Schematics", data) +
           obj("SubRegions", obj("c", point("Pos", 0, 0, 0))) +
           point("Origin", 12, 64, 12) + integer("Mirror", 2) + text("ReplaceMode", "all"), True)
    expect(b"completed blocks=2")
    for x, side, item in [(11, "left", b"diamond"), (12, "right", b"stick")]:
        verify(f"{x} 64 12 chest[type={side},facing=north]")
        pos = struct.pack(">Q", (x << 38) | (12 << 12) | 64)
        cli.payload("litematics", 3, pos)
        cli.pump()
        reply = cli.get("litematics", 5)[-1]
        assert reply[:8] == pos and b"minecraft:" + item in decode(reply[8:], True)
    print("PASS mirrored double chest sides and contents")
    upload(cli, schematic(10, invalid=True), True)
    expect(b"bad palette index")
    verify("10 64 8 air")
    cli.payload("litematics", 13, vi(2) + b"too long")
    expect(b"invalid slice")
    layers = text("PasteLayerBehavior", "rendered_only") + obj(
        "RenderLayerRange", text("mode", "single_layer") + text("axis", "z") +
        integer("layer_single", 11))
    upload(cli, schematic(10, extra=layers), True)
    expect(b"completed blocks=1 entities=0")
    verify("10 64 11 gold_block")
    verify("10 64 8 air")

    def area(task, x1, x2, fields=b""):
        box = point("pos1", x1, 64, 11) + point("pos2", x2, 64, 11)
        cli.payload("litematics", 14, compound(text("Task", task) + objects("Boxes", box) + fields, True))

    area("Fill", 8, 11, obj("FillState", state("iron_block")) + obj("ReplaceState", state("gold_block")))
    expect(b"completed blocks=3")
    verify("8 64 11 air")
    verify("9 64 11 iron_block")
    area("Delete", 8, 11)
    expect(b"completed blocks=3")
    verify("10 64 11 air")
    # Force a ticket outside the normal view and simulation distances.
    area("Fill", 496, 496, obj("FillState", state("iron_block")))
    for _ in range(50):
        cli.pump(0.1)
        if any(b"Servux |" in m for m in cli.chat):
            break
    expect(b"completed blocks=1", 0.05)
    verify("496 64 11 iron_block")
    area("Fill", 15, 16, obj("FillState", state("diamond_block")) + integer("Interval", 80))
    cli.pump(0.3)
    cli.send(7, string("servux cancel"))
    expect(b"cancelled blocks=1")
    verify("15 64 11 diamond_block")
    cli.payload("litematics", 13, vi(500) + b"incomplete")
    cli.payload("litematics", 17, compound(modern=True))
    expect(b"cancelled")
    print("PASS malformed uploads, layer filter, fill, delete, cancellation")

def exercise(cmd, port):
    cmd("fill 1 63 1 12 63 12 stone")
    cmd("setworldspawn 5 64 3")
    cli = Client(port, register_projection=True)
    cmd("tp Tester 5.5 64 3.5")
    cmd("setblock 6 64 5 chest")
    cmd("summon minecart 7 64 5")
    cli.pump()
    versions = dict(entity_data=1, tweaks=1, litematics=1, hud_metadata=2, structures=2)
    advertised = next(data for key, data in cli.replies if key == "minecraft:register")
    assert all(("servux:" + name).encode() in advertised.split(b"\0") for name in versions)
    pos = struct.pack(">Q", (6 << 38) | (5 << 12) | 64)
    assert cli.entities
    entity = vi(cli.entities[-1])
    cli.payload("entity_data", 2, compound(integer("version", 2)))
    cli.payload("entity_data", 3, pos)
    cli.send(7, string("servux protocol legacy"))
    cli.pump()
    assert cli.get("entity_data", 1) and not cli.get("entity_data", 5)
    assert not any(b"protocol = legacy" in line for line in cli.chat)
    # A client with its metadata loop locked can still decode S2C metadata.
    # Advertised channel + MiniHUD v2 alone must never select a codec in auto.
    def link(expected):
        cli.chat.clear()
        cli.send(7, string("servux status"))
        cli.pump()
        assert any(b"litematics = " + expected in m for m in cli.chat), cli.chat[-2:]

    link(b"advertised")
    assert not cli.get("litematics", 1)
    cmd("servux protocol modern")
    cli.pump()
    meta, = cli.get("litematics", 1)
    assert integer("version", 2) in meta and b"servux-fabric-" in meta
    link(b"modern offered")
    cli.payload("litematics", 3, pos)
    upload(cli, schematic(9), True)
    cli.pump()
    assert any(b"requires creative mode" in m for m in cli.chat)
    assert not cli.get("litematics", 5)
    link(b"modern offered")
    cmd("op Tester")
    cli.payload("litematics", 3, pos)
    cli.pump()
    assert b"minecraft:chest" in decode(cli.get("litematics", 5)[-1][8:], True)
    link(b"modern active")
    cli.replies.clear()
    cli.send(22, string("minecraft:unregister") + b"servux:litematics")
    cli.pump()
    link(b"unregistered")
    cli.send(7, string("servux handshake legacy"))
    cli.pump()
    assert not cli.get("litematics", 1)
    cli.send(7, string("servux handshake modern"))
    cli.pump()
    assert len(cli.get("litematics", 1)) == 1
    link(b"modern offered")
    cli.payload("litematics", 2, compound(integer("version", 99)))
    cli.pump()
    link(b"unsupported version")
    cli.payload("litematics", 2, compound(integer("version", 2)))
    cli.pump()
    link(b"modern requested")
    print("PASS silent Litematica recovery, permissions, status and explicit negotiation")
    for modern in [False, True]:
        mode = "modern" if modern else "legacy"
        cli.switch(mode)
        cli.payload("entity_data", 2, compound(integer("version", 1 if modern else 2)))
        cli.pump()
        assert not cli.get("entity_data", 1)
        for channel, version in versions.items():
            mod = {"litematics": "litematica", "tweaks": "tweakeroo"}.get(channel, "minihud")
            fields = (integer("version", version + 1) if modern else
                      b"\x08" + utf("version") + utf(mod + "-fabric-26.1-test"))
            cli.payload(channel, 3 if channel == "structures" else 2, compound(fields))
        cli.pump()
        for channel, version in versions.items():
            metadata = cli.get(channel, 1)[-1]
            assert integer("version", version + modern) in metadata
            assert b"servux-fabric-" in metadata
        assert b"spawnPosX" in cli.get("hud_metadata", 1)[-1]
        assert b"isRaining" in decode(cli.get("hud_metadata", 5)[-1], modern)
        prefix = b"" if modern else vi(537)
        for name in ["entity_data", "tweaks", "litematics"]:
            cli.payload(name, 3, prefix + pos)
            cli.payload(name, 4, prefix + entity)
        cli.payload("hud_metadata", 4, compound(modern=modern))
        if not modern:
            cli.payload("structures", 11, compound())
        cli.payload("hud_metadata", 6, compound(modern=modern))
        task = b"\x08" + utf("Task") + utf("BulkEntityRequest")
        cli.payload("litematics", 7, bytes(8) + compound(task, modern))
        cli.pump(0.6)
        for name in ["entity_data", "tweaks", "litematics"]:
            block = cli.get(name, 5)[-1]
            assert block.startswith(pos) and b"minecraft:chest" in decode(block[8:], modern)
            mob = cli.get(name, 6)[-1]
            assert mob.startswith(entity) and b"minecart" in decode(mob[len(entity):], modern)
        assert b"spawnDimension" in decode(cli.get("hud_metadata", 3)[-1], modern)
        if not modern:
            assert len(cli.get("hud_metadata", 3)) >= 2
        for channel, code, field in [("litematics", 11, b"BulkEntityReply"),
                                     ("hud_metadata", 11, b"RecipeManager"),
                                     ("structures", 2, b"Structures")]:
            packets = cli.get(channel, code)
            assert packets, (channel, code)
            buf = io.BytesIO(b"".join(packets))
            count = number(buf)
            assert count == len(buf.getbuffer()) - buf.tell()
            if not modern and channel == "litematics":
                assert number(buf) == 0xffffffff
            data = decode(buf.read(), modern)
            assert field in data
            if channel == "litematics":
                assert b"minecraft:chest" in data and b"minecart" in data
            if channel == "hud_metadata":
                assert b"minecraft:acacia_boat" in data
            print(mode, channel, count, "bytes")
        cli.replies.clear()
        cli.payload("litematics", 7, bytes(8) + b"\x00\x00\x00\x03bad")
        cli.payload("entity_data", 3, prefix + pos + b"\0")
        if modern:
            cli.payload("entity_data", 7, compound(modern=True))
            cli.payload("entity_data", 3, pos)
        cli.pump()
        assert not cli.get("entity_data", 5) and not cli.get("litematics", 11)
    cli.switch("auto")
    cli.payload("entity_data", 2, compound(integer("version", 1)))
    cli.payload("entity_data", 3, vi(1) + pos)
    cli.payload("tweaks", 2, compound(integer("version", 2)))
    cli.payload("tweaks", 3, pos)
    cli.pump()
    assert b"chest" in decode(cli.get("entity_data", 5)[-1][8:], False)
    assert b"chest" in decode(cli.get("tweaks", 5)[-1][8:], True)
    cli.switch("legacy")
    cli.payload("entity_data", 3, vi(1) + pos)
    cli.payload("tweaks", 3, pos)
    cli.pump()
    assert cli.get("entity_data", 5) and not cli.get("tweaks", 5)
    cli.switch("modern")
    cli.payload("entity_data", 3, vi(1) + pos)
    cli.payload("tweaks", 3, pos)
    cli.pump()
    assert not cli.get("entity_data", 5) and cli.get("tweaks", 5)
    cli.chat.clear()
    upload(cli, schematic(9), True)
    cli.pump()
    assert any(b"requires creative mode" in m for m in cli.chat)
    cmd("gamemode creative Tester")
    cmd("fill 3 64 6 6 65 6 air")
    cmd("fill 3 63 6 6 63 6 stone")
    cli.pump()

    # Item / state IDs from assets/protocol775/{items,block_states}.tsv.
    # Observer facing east, oak log Z, forced double slab (must stay single).
    for seq, (item, code, expected) in enumerate([(727, 10, {14854, 14855}),
                                                  (134, 4, {138}),
                                                  (284, 4, {13399})], 1):
        cli.send(56, struct.pack(">h", 36) + vi(1) + vi(item) + vi(0) + vi(0))
        clicked = ((seq + 2) << 38) | (6 << 12) | 63
        cli.send(66, vi(0) + struct.pack(">Q", clicked) + vi(1) +
                 struct.pack(">fff??", 2.5 + code, 1.0, 0.5, False, False) + vi(seq))
        cli.pump()
        actual = cli.blocks.get(clicked + 1)
        assert actual in expected, (item, actual, expected)
    print("PASS Easy Place V3 observer direction, log axis and slab protection")
    task_tests(cmd, cli)
    cli.file.close()
    cli.sock.close()
    print("PASS mixed auto, legacy, modern, permissions, malformed packets")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "assets", "eula"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="tuff-servux-") as name:
        folder = Path(name)
        shutil.copyfile(args.eula, folder / "eula.txt")
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        (folder / "server.properties").write_text(f"""server-ip=127.0.0.1
server-port={port}
online-mode=false
network-compression-threshold=-1
view-distance=3
simulation-distance=3
spawn-protection=0
allow-flight=true
generate-structures=false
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
            process.stdin.write(text + "\n")
            process.stdin.flush()
            time.sleep(0.25)

        threading.Thread(target=reader, daemon=True).start()
        try:
            assert ready.wait(60) and process.poll() is None
            print("server SHA256", hashlib.sha256(args.server.read_bytes()).hexdigest())
            exercise(command, port)
        finally:
            if process.poll() is None:
                command("stop")
                try:
                    process.wait(timeout=25)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    main()
