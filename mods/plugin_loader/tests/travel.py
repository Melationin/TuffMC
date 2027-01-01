"""Run with --server /path/to/tuff_server --eula accepted/eula.txt."""
import argparse
import io
from pathlib import Path
import shutil
import struct
import tempfile

from interaction import install
from live import check, number, session, string


def exercise(console, admin):
    console.run("tp DemoAdmin 3 64 3", "commands.teleport.success")
    console.step(4)
    admin.suggest("plugi", set())
    packets = []
    read_packet = admin.packet

    def trace():
        kind, body = read_packet()
        if kind == 82:  # protocol775 respawn
            packets.append("respawn")
        elif kind == 72:  # player_position, acknowledged by live.Player
            data = io.BytesIO(body.getbuffer()[body.tell():])
            number(data)
            packets.append(struct.unpack(">ddd", data.read(24)))
        return kind, body

    admin.packet = trace
    for stage in ("local", "out", "back", "check", "drive", "park"):
        if stage == "drive":
            console.step(65)  # native boarding cooldown
        if stage == "park":
            admin.send(34, struct.pack(">dddff?", 10, 65, 7, 0, 0, False))
            admin.suggest("plugi", set())
        for _ in range(50):
            start = len(admin.messages)
            admin.send(7, string("travelcheck " + stage))
            admin.suggest("plugi", set())
            replies = admin.messages[start:]
            if "travel-wait" not in replies:
                check("travel-pass" in replies, (stage, replies, packets))
                break
            console.step(5)
        else:
            raise RuntimeError("dimension chunk not resident")
        console.step(4)
        admin.suggest("plugi", set())
        print("PASS", stage, packets)
    check(packets == [(6,65,7), "respawn", (8,65,7), "respawn", (9,65,7)], packets)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-travel-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        install(folder, "test.travel", Path(__file__).with_name("travel_plugin.cpp").read_text())
        with session(args.server.resolve(), folder) as (console, admin, guest):
            exercise(console, admin)
