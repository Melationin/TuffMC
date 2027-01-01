"""Two real 775 connections and two disposable SDK 1.4 plugins."""
import argparse
from pathlib import Path
import shutil
import struct
import tempfile

from interaction import install
from live import check, session
from server import capture, tag


def exercise(console, admin, guest):
    a, g = capture(admin), capture(guest)
    admin.commands({"bossprobe": "boss-pass", "otherboss stale": "stale-pass"})
    guest.suggest("plugi", set())

    def bars(packets):
        return [body for kind, body in packets if kind == 9]

    first, second = bars(a), bars(g)
    check(len(first) == 6 and len(second) == 4, (first, second))
    old, active = first[0][:16], second[-1][:16]
    check(old != active, "reused UUID")
    progress = lambda n: struct.pack(">f", n)
    style = bytes([6, 4, 7])
    add = b"\x00" + tag("next")
    check(first == [old + body for body in (
        b"\x00" + tag("first") + progress(.25) + bytes([1, 1, 0]),
        b"\x02" + progress(.75), b"\x03" + tag("next"),
        b"\x04" + style[:2], b"\x05\x07", b"\x01")], first)
    check(second == [old + add + progress(.75) + style,
                     old + b"\x02" + progress(1), old + b"\x01",
                     active + add + progress(1) + style], second)
    xp = (103, progress(.5) + bytes([3, 32]))
    check(xp in a and xp not in g, "private XP packet")
    console.run("plugin disable test.otherboss", r"PLUGIN OK disable test\.otherboss$")
    guest.suggest("plugi", set())
    check(bars(g) == second, "unrelated disable removed bar")
    console.run("plugin disable test.boss", r"PLUGIN OK disable test\.boss$")
    guest.suggest("plugi", set())
    check(bars(g) == second + [active + b"\x01"], "missing retirement REMOVE")
    console.run("plugin enable test.boss", r"PLUGIN OK enable test\.boss$")
    admin.commands({"bossprobe stale": "stale-pass"})
    check(bars(a) == first, "hidden viewer received packets")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--eula", required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-boss-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        fixture = Path(__file__).with_suffix(".cpp").read_text(encoding="utf8")
        install(folder, "test.boss", fixture)
        install(folder, "test.otherboss", "#define OTHER_PLUGIN\n" + fixture)
        (folder / "plugins.enabled").write_text("test.boss\ntest.otherboss\n")
        for manifest in folder.glob("plugins/*/plugin.toml"):
            manifest.write_text(manifest.read_text().replace("min_abi_minor = 3", "min_abi_minor = 4"))
        with session(args.server.resolve(strict=True), folder) as clients:
            exercise(*clients)
    print("PASS boss visibility, ownership, retirement and XP")
