"""Exercise /player via Minecraft 26.1 and verify the visible player lifecycle."""
from pathlib import Path
import io
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(root / "tools/mixin"))
from test_apple import Client, number, require, string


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


def chat_parts(packet):
    """Decode the subset of 775 anonymous NBT used by the Carpet menu."""
    data = io.BytesIO(packet)

    def integer(size):
        return int.from_bytes(data.read(size), "big")

    def read(kind):
        if kind == 1:
            return integer(1)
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

    root = read(integer(1))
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


def verify(client):
    client.only(16, string("carpet"))
    verify_settings(client)
    client.command("player Helper spawn at 6.5 65 6.5 facing 0 0")
    info = client.only(70, string("Helper"))
    info.read(1)
    require(number(info) == 1, "expected one fake player")
    uuid = info.read(16)
    entity = client.only(1, uuid)
    ident = number(entity)
    require(entity.read(16) == uuid and number(entity) == 155, "wrong player entity")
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
             "--ticks", "320", "--chunk", "0,0", "--no-tick-report",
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
                    verify(client)
                finally:
                    client.close()
            finally:
                if proc.poll() is None:
                    print(proc.communicate("stop\n", timeout=15)[0])
            require(proc.returncode == 0, "unclean shutdown")


if __name__ == "__main__":
    main()
