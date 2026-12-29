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


def verify(client):
    client.only(16, string("carpet"))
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
