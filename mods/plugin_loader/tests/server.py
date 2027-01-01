"""Run with --server tuff_server --eula eula.txt --plugin server_probe.so.

Requires the plugin_loader build. Reuses live.py's disposable flat server,
frozen ticks, permission setup and two uncompressed offline 775 connections.
"""
import argparse
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

from live import check, component, session, string


def capture(player):
    packets = []
    original = player.packet

    def packet():
        kind, body = original()
        packets.append((kind, body.getvalue()[body.tell():]))
        return kind, body

    player.packet = packet
    return packets


def tag(value):
    data = value.encode("ascii")
    return b"\x08" + struct.pack(">H", len(data)) + data


def exercise(console, admin, guest):
    console.run("plugin load test.server", r"PLUGIN OK load test\.server$")
    admin.until(lambda: "serverprobe" in admin.trees[-1], "serverprobe tree")
    guest.commands(["serverprobe"], denied=True)
    packets = capture(admin)
    other = capture(guest)
    admin.send(7, string("serverprobe"))
    admin.suggest("plugi", set())
    guest.suggest("plugi", set())
    check("server-pass" in admin.messages, admin.messages[-10:])
    for client in (admin, guest):
        check(client.messages.count("server-all") == 1, client.messages[-10:])
    alias = b"\x20\x01" + guest.uuid.bytes
    expected = [
        (38, b"\x03" + struct.pack(">f", 0)),
        (104, struct.pack(">fBf", 20, 16, 3.5)),
        (115, struct.pack(">iii", 2, 10, 3)),
        (112, tag("server-sub")),
        (114, tag("server-title")),
        (87, tag("server-bar")),
        (122, tag("server-header") + tag("server-footer")),
        (70, alias + b"\x01" + tag("server-alias")),
        (70, alias + b"\x00"),
        (22, string("minecraft:ender_pearl") + b"\x14"),
        (24, string("test.server:probe") + bytes([0, 42, 0, 255])),
    ]
    for item in expected:
        check(item in packets, f"missing packet {item!r}")
        check(item not in other, f"unintended recipient {item!r}")
    check(any(k == 121 and b"server-styled" in b and b"#12ab34" in b and
              b"bold" in b for k, b in packets), "styled component")
    check(any(k == 103 and b[4:] == b"\x01\x02" for k, b in packets), "XP")
    for kind in (47, 117, 119):
        check(any(k == kind for k, _ in packets), f"missing effect {kind}")
    admin.send(7, string("serverprobe kick"))
    admin.until(lambda: any(m.startswith(("server-kicked", "server-fail"))
                            for m in admin.messages), "kick reply")
    check("server-kicked" in admin.messages, admin.messages[-10:])
    for _ in range(128):
        kind, body = guest.packet()
        if kind == 32:
            check(component(body) == "server-kick", "disconnect reason")
            break
    else:
        raise RuntimeError("guest did not receive a disconnect")
    console.run("plugin disable test.server", r"PLUGIN OK disable test\.server$")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "eula", "plugin"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--loader", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="tuff-server-api-") as tmp:
        folder = Path(tmp).resolve()
        shutil.copyfile(args.eula, folder / "eula.txt")
        with session(args.server.resolve(strict=True), folder) as clients:
            package = folder / "plugins" / "test.server"
            package.mkdir(parents=True)
            shutil.copyfile(Path(__file__).with_suffix(".toml"), package / "plugin.toml")
            shutil.copyfile(args.plugin, package / "server_probe.so")
            if args.loader:
                subprocess.run([args.loader.resolve(), folder / "plugins"], check=True)
            exercise(*clients)
    print("PASS test.server two-client protocol 775")


if __name__ == "__main__":
    main()
