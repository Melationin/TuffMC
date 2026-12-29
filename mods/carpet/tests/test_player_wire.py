"""Exercise /player via Minecraft 26.1 and verify the visible player lifecycle."""
from pathlib import Path
import io
import json
import socket
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(root / "tools/mixin"))
from test_apple import Client, number, require, string, vi


class Observer(Client):
    def __init__(self, port):
        self.events = []
        super().__init__(port, "Observer", -1)

    def packet(self):
        kind, payload = super().packet()
        self.events.append((kind, payload.getvalue()[payload.tell():]))
        return kind, payload

    def command(self, line):
        self.send(7, string(line))
        self.pump(0.55)

    def only(self, kind, contains):
        hits = [data for packet, data in self.events if packet == kind and contains in data]
        require(len(hits) == 1, (kind, len(hits), [b[:100] for k, b in self.events if k == 121]))
        return io.BytesIO(hits[0])


def read_nbt(data):
    """Subset of 775 anonymous NBT used by Carpet."""
    def integer(size):
        return int.from_bytes(data.read(size), "big")

    def read(kind):
        if kind == 1:
            return integer(1)
        if kind == 3:
            return integer(4)
        if kind == 8:
            return data.read(integer(2)).decode()
        if kind == 9:
            element = integer(1)
            return [read(element) for _ in range(integer(4))]
        if kind == 10:
            fields = {}
            while child := integer(1):
                key = read(8)
                fields[key] = read(child)
            return fields
        raise AssertionError(f"unexpected NBT type {kind}")

    return read(integer(1))


def chat_parts(packet):
    data = io.BytesIO(packet)
    root = read_nbt(data)
    require(data.read() == b"\0", "expected non-overlay system chat")
    return root.get("extra", [])


def verify_settings(client):
    def page(command):
        start = len(client.events)
        client.command(command.removeprefix("/"))
        return [part for kind, packet in client.events[start:] if kind == 121
                for part in chat_parts(packet)]

    def find(parts, text):
        hits = [p for p in parts if p["text"].strip() == text]
        require(len(hits) == 1, (text, [p["text"] for p in parts]))
        return hits[0]

    def click(part, action, command):
        require(part["click_event"] == {"action": action, "command": command}, part)
        hover = part["hover_event"]
        require(hover["action"] == "show_text" and hover["value"]["text"], hover)
        return part["click_event"]["command"]

    home = page("/carpet")
    require(find(home, "Current Carpet Mod settings:")["bold"], home)
    require(any(p["text"].startswith("Carpet Mod version: ") and p["color"] == "gray"
                for p in home), home)
    require(not any("pushLimit" in p["text"] for p in home), home)
    find(home, "Browse categories:")
    category = find(home, "[TNT]")
    require(category["color"] == "aqua", category)
    rules = page(click(category, "run_command", "/carpet list tnt"))
    require(not any("pushLimit" in p["text"] for p in rules), rules)
    name = find(rules, "- tntDoNotUpdate")
    detail = page(click(name, "run_command", "/carpet tntDoNotUpdate"))
    find(detail, "false (default value)")
    selected = find(detail, "false")
    require(selected["underlined"] and selected["bold"] and "click_event" not in selected, selected)
    command = click(find(detail, "true"), "suggest_command", "/carpet tntDoNotUpdate true")
    page(command)
    changed = page("/carpet")
    find(changed, "- tntDoNotUpdate")
    require(find(changed, "[true]")["underlined"], changed)
    page(click(find(changed, "[false]"), "suggest_command", "/carpet tntDoNotUpdate false"))
    require(not any("tntDoNotUpdate" in p["text"] for p in page("/carpet")), "reset failed")
    print("PASS protocol 775 interactive /carpet home, tags, detail, change and restore")


def verify_carpet_protocol(client):
    channel = string("carpet:hello")

    def payloads(start):
        return [read_nbt(io.BytesIO(data[len(channel):])) for kind, data in client.events[start:]
                if kind == 24 and data.startswith(channel)]

    def text(value):
        raw = value.encode()
        return len(raw).to_bytes(2, "big") + raw

    def field(key, value):
        return b"\x08" + text(key) + text(value)

    def send(data):
        start = len(client.events)
        client.send(22, channel + b"\x0a" + data + b"\0")
        client.pump(0.4)
        return payloads(start)

    greeting, = payloads(0)
    require(greeting.get("69"), greeting)
    request = b"\x0a" + text("clientCommand") + field("id", "abc") + field("command", "carpet") + b"\0"
    require(not send(request), "command before hello")
    response, = send(field("420", "26.1"))
    rules = response["Rules"]
    require(rules["pushLimit"] == {"Manager": "carpet", "Rule": "pushLimit", "Value": "12"}, rules)
    additions = {"cleanLogs", "placementRotationFix", "updateSuppressionBlock", "chainStone",
                 "antiCheatDisabled", "creativeNoClip", "simulationDistance", "viewDistance", "renewableCoral"}
    require(additions <= rules.keys(), additions - rules.keys())
    start = len(client.events)
    client.command("carpet pushLimit 13")
    delta, = payloads(start)
    require(list(delta["Rules"]) == ["pushLimit"] and delta["Rules"]["pushLimit"]["Value"] == "13", delta)
    reply, = send(request)
    result = reply["clientCommand"]
    require(result["id"] == "abc" and result["return"] >= 1 and
            any("pushLimit" in x for x in result["output"]), result)
    client.command("carpet pushLimit 12")
    start = len(client.events)
    client.command("carpet hopperCounters true")
    require(any(kind == 16 and string("counter") in data for kind, data in client.events[start:]),
            "missing refreshed command tree")
    client.command("carpet hopperCounters false")
    client.command("carpet language zh_cn")
    start = len(client.events)
    client.command("carpet")
    require(any(k == 121 and "浏览分类".encode() in p for k, p in client.events[start:]), "language")
    client.command("carpet creativeNoClip")
    require(any(k == 121 and "创造玩家".encode() in p for k, p in client.events[start:]), "translated no clip")
    client.command("carpet language en_us")
    start = len(client.events)
    client.command("log tps")
    client.pump(1.1)
    require(any(k == 122 and b"TPS:" in p for k, p in client.events[start:]), "missing tab footer")
    client.command("log clear")
    client.command("log tnt full")
    client.command("log explosions full")
    start = len(client.events)
    client.command("summon minecraft:tnt 4 72 4 {fuse:3s}")
    lines = [p for k, p in client.events[start:] if k == 121]
    require(any(b" P " in p or b"P [" in p for p in lines) and
            any(b"power:" in p for p in lines), lines)
    client.command("log clear")
    print("PASS carpet:hello", greeting, len(rules), "rules, delta, RPC, commands, language, HUD, TNT, explosions")


def verify_movement(client):
    # Packet IDs from assets/protocol775/packet_ids.tsv. Send a real client
    # preference above the default server cap, then reduce and restore both.
    client.send(14, string("en_us") + bytes([16, 0, 1, 127, 1, 0, 1, 0]))
    client.pump(.25)
    for key, value, kind, expected in [
        ("viewDistance", 12, 95, 12), ("viewDistance", 20, 95, 16),
        ("viewDistance", 0, 95, 3), ("simulationDistance", 5, 111, 5),
        ("simulationDistance", 0, 111, 10)
    ]:
        start = len(client.events)
        client.command(f"carpet {key} {value}")
        updates = [data for k, data in client.events[start:] if k == kind]
        require(updates == [vi(expected)], (key, value, updates))

    client.command("gamemode creative Observer")
    client.command("tp Observer 8.5 65 8.5")
    client.command("setblock 9 65 8 stone")
    client.send(40, b"\x02")
    client.pump(.25)

    def move(x, rejected):
        before = client.teleports
        client.send(30, struct.pack(">dddB", x, 65., 8.5, 0))
        client.pump(.4)
        require(client.teleports - before == int(rejected), ("movement", x, rejected, client.teleports - before))

    move(9.5, True)
    client.command("carpet antiCheatDisabled true")
    move(9.5, True)
    client.command("carpet antiCheatDisabled false")
    client.command("carpet creativeNoClip true")
    move(9.5, False)
    move(8.5, False)
    client.send(40, b"\0")
    client.pump(.25)
    move(9.5, True)
    client.command("carpet creativeNoClip false")
    client.command("setblock 9 65 8 air")
    print("PASS dynamic view and simulation packets, creative flight, wall and landing")


def status(port):
    with socket.create_connection(("127.0.0.1", port), timeout=3) as conn:
        handshake = b"\0" + vi(775) + string("localhost") + port.to_bytes(2, "big") + b"\x01"
        conn.sendall(vi(len(handshake)) + handshake + b"\x01\0")
        with conn.makefile("rb") as stream:
            data = io.BytesIO(stream.read(number(stream)))
            require(number(data) == 0, "expected status response")
            return json.loads(data.read(number(data)))["players"]


def verify(client, port):
    client.only(16, string("carpet"))
    verify_settings(client)
    verify_carpet_protocol(client)
    verify_movement(client)
    client.command("player Helper spawn at 6.5 65 6.5 facing 0 0")
    info = client.only(70, string("Helper"))
    info.read(1)
    require(number(info) == 1, "expected one fake player")
    uuid = info.read(16)
    entity = client.only(1, uuid)
    ident = number(entity)
    require(entity.read(16) == uuid and number(entity) == 155, "wrong player entity")
    players = status(port)
    require(players["online"] == 1 and all(e["name"] != "Helper" for e in players.get("sample", [])), players)
    client.command("carpet allowListingFakePlayers true")
    players = status(port)
    require(players["online"] == 2 and any(e["name"] == "Helper" for e in players["sample"]), players)
    client.command("carpet pingPlayerListLimit 0")
    players = status(port)
    require(players["online"] == 2 and not players.get("sample"), players)
    client.command("carpet pingPlayerListLimit 12")
    client.command("carpet allowListingFakePlayers false")
    print("PASS status sample, fake visibility and list limit")
    client.command("player Helper move forward")
    client.command("player Helper stop")
    client.command("player Helper kill")
    client.only(69, uuid)
    removed = []
    for kind, data in client.events:
        if kind == 77:
            msg = io.BytesIO(data)
            removed.extend(number(msg) for _ in range(number(msg)))
    require(ident in removed, "missing player removal")
    print("PASS protocol 775 command tree, /player, player info and entity lifecycle")


def main():
    with tempfile.TemporaryDirectory() as temp:
        with subprocess.Popen(
            [Path(sys.argv[1]).resolve(), "--port", "0", "--bind", "127.0.0.1",
             "--ticks", "1100", "--view-distance", "3", "--simulation-distance", "10", "--chunk", "0,0", "--no-tick-report",
             "--spawn", "8.5,65,8.5", "--assets", root / "assets/protocol775",
             "--no-online-mode", "--compression-threshold", "-1", "--command-permission-level", "4"],
            cwd=temp, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, encoding="utf-8"
        ) as proc:
            try:
                for line in proc.stdout:
                    if line.startswith("LISTENING"):
                        port = int(line.split()[1].split(":")[1])
                        break
                    print(line.rstrip())
                else:
                    raise RuntimeError("Server did not start")
                client = Observer(port)
                try:
                    verify(client, port)
                finally:
                    client.close()
            finally:
                if proc.poll() is None:
                    print(proc.communicate("stop\n", timeout=15)[0])
            require(proc.returncode == 0, "unclean shutdown")


if __name__ == "__main__":
    main()
