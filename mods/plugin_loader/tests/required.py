"""Live required-plugin failure, rollback, recovery and process-local release.

Run with a Linux loader-only server and an existing accepted EULA. All worlds,
packages and candidates are disposable. Redirect stdout to keep the TCP trace.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from live import check
from mining import ITEMS, arena, coords

HERE = Path(__file__).resolve().parent
ID = "test.guard"
BOX, STONE, FLOWER = (1, 64, 1), (3, 64, 1), (2, 64, 1)


def build(root, version, mode):
    package = root / version
    package.mkdir(parents=True)
    (package / "plugin.toml").write_text(f"""[plugin]
schema = 1
id = "{ID}"
version = "{version}"
abi_major = 1
min_abi_minor = 1
requires = ["break.before@1"]
[library]
linux_x86_64 = "guard.so"
""", encoding="ascii")
    subprocess.run(["g++", "-std=c++20", "-fPIC", "-shared", "-fvisibility=hidden",
                    "-I", HERE.parent / "sdk/include", f'-DGUARD_VERSION="{version}"',
                    f'-DGUARD_MODE="{mode}"', HERE / "guard_fixture.cpp",
                    "-o", package / "guard.so"], check=True)


def missing(server, folder):
    # A separate world keeps failed startup from seeding the live test.
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    (folder / "server.properties").write_text(
        f"server-ip=127.0.0.1\nserver-port={port}\nonline-mode=false\n"
        "level-type=minecraft:flat\ngenerate-structures=false\n", encoding="ascii")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith("TUFF_") or k in ("TUFF_ASSETS_DIR", "TUFF_PATHS_ASSETS")}
    # Queue a normal stop so a mistakenly accepting build cannot run forever.
    result = subprocess.run([server, "--nogui"], cwd=folder, env=env, input="stop\n",
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, errors="replace", timeout=120)
    print(result.stdout, flush=True)
    check(result.returncode > 0 and "Done (" not in result.stdout and "LISTENING " not in result.stdout and
          re.search(r"test\.guard.*missing or aliased package", result.stdout),
          f"expected required-package startup failure, exit={result.returncode}")


def manage(c, verb, error=False):
    outcome = "ERROR" if error else "OK"
    reply = c.run(f"plugin {verb} {ID}", rf"PLUGIN (OK|ERROR) {verb} test\.guard(?: |$)",
                  expect_error=error)
    check(reply[1] == outcome, f"{verb}: expected {outcome}, got {reply.string}")
    if verb == "disable" and error:
        check("required" in reply.string, f"unrelated disable failure: {reply.string}")
    if verb == "release":
        check(any("PLUGIN AUDIT local release test.guard" in line for line in c.tail),
              "release was not audited")


def active(c, version):
    c.run("plugin list", rf"PLUGIN test\.guard {re.escape(version)} active\b")


def replace(c, folder, packages, version, fail=False):
    target = folder / "plugin-updates" / ID
    if target.exists():
        # Retain previous candidates. Never overwrite an already mapped image.
        target.rename(packages / ("prior-to-" + version))
    shutil.copytree(packages / version, target)
    manage(c, "replace", error=fail)
    if fail:
        check(any(f"GUARD {version} fail-after-listen" in line for line in c.tail),
              "replacement failed before candidate listener registration")
    else:
        active(c, version)


def dig(game, player, pos, success=False, marker=None):
    c = game.c
    state = player.blocks[pos]
    check(state != 0, f"nothing to mine at {pos}")
    start = len(player.events)
    player.dig(pos, broken=success)  # START on the real protocol 775 connection.
    if marker:
        event = c.run(None, rf"GUARD {re.escape(marker)} {coords(pos)} action=([1-9]\d*)")
        if marker == "2.0.0 throw":
            # Match the exception to this action, not an unrelated failure.
            c.run(None, rf"PLUGIN FAULT event test\.guard action={event[1]}\b")
    game.result(pos, 0 if success else state, 0)
    if not success:
        updates = [e for e in player.events[start:] if e[:2] == ("block", pos)]
        check(updates == [("block", pos, state)], f"incorrect denial updates: {updates}")


def intact(c):
    c.expect("if block 1 64 1 shulker_box")
    c.expect('if data block 1 64 1 Items[{id:"minecraft:diamond",count:3}]')
    c.expect("unless entity " + ITEMS)


def exercise(server, folder, packages):
    with arena(server, folder) as game:
        c = game.c
        active(c, "1.0.0")
        manage(c, "disable", error=True)
        game.place(BOX, 'shulker_box{Items:[{Slot:0b,id:"minecraft:diamond",count:3}]}')
        dig(game, game.m, BOX, marker="1.0.0 deny")
        intact(c)

        # A staged listener that failed activation cannot displace the old one.
        replace(c, folder, packages, "1.1.0", fail=True)
        active(c, "1.0.0")
        dig(game, game.m, BOX, marker="1.0.0 deny")
        intact(c)
        # Keep submitting real mining packets across a deny -> deny replacement.
        # A missing veto would remove the box. A double dispatch would produce
        # an extra guard record for the same action.
        target = folder / "plugin-updates" / ID
        target.rename(packages / "after-failure")
        shutil.copytree(packages / "1.2.0", target)
        trace = []
        for i in range(12):
            if i == 2:
                print("plugin replace test.guard", file=c.proc.stdin, flush=True)
            game.m.dig(BOX)
            event = c.run(None, r"GUARD (1\.[02]\.0) deny 1 64 1 action=([1-9]\d*)")
            trace.append((event[1], int(event[2])))
        active(c, "1.2.0")
        versions, actions = zip(*trace)
        check(versions[0] == "1.0.0" and versions[-1] == "1.2.0" and
              versions == tuple(sorted(versions)) and len(set(actions)) == 12, trace)
        print("PASS protected swap", trace)
        intact(c)
        replace(c, folder, packages, "2.0.0")
        dig(game, game.m, BOX, marker="2.0.0 throw")
        intact(c)
        manage(c, "disable", error=True)

        # Another player (OP), target and game mode must also be protected.
        game.place(STONE)
        dig(game, game.w, STONE)
        game.survival(STONE, False, delayed=True)
        c.run("setblock 2 63 1 dirt", "commands.setblock.success")
        game.place(FLOWER, "sunflower[half=lower]")
        game.place((2, 65, 1), "sunflower[half=upper]")
        game.mode("survival")
        dig(game, game.m, FLOWER)
        c.expect("if block 2 64 1 sunflower[half=lower]")
        c.expect("if block 2 65 1 sunflower[half=upper]")
        game.mode("creative")
        intact(c)

        replace(c, folder, packages, "2.1.0", fail=True)
        dig(game, game.m, BOX)
        dig(game, game.w, STONE)
        intact(c)
        replace(c, folder, packages, "3.0.0")
        manage(c, "disable", error=True)
        dig(game, game.w, STONE, True, "3.0.0 allow")
        dig(game, game.m, BOX, True, "3.0.0 allow")
        c.expect("if entity " + ITEMS)
        c.run("kill " + ITEMS, "commands.kill.success")

        replace(c, folder, packages, "4.0.0")
        game.place(STONE)
        dig(game, game.m, STONE, marker="4.0.0 deny")
        manage(c, "release")
        # Release only removes required status. The active listener still vetoes.
        dig(game, game.m, STONE, marker="4.0.0 deny")
        manage(c, "disable")
        dig(game, game.m, STONE, True)
        c.run("deop DemoAdmin", "Made DemoAdmin no longer a server operator")

    check((folder / "plugins.required").read_text().splitlines() == [ID],
          "release edited persistent required policy")
    with arena(server, folder, restart=True) as game:
        # Replacement persistence is independent of process-local release.
        version = game.c.run("plugin list", r"PLUGIN test\.guard ([14]\.0\.0) active\b")[1]
        manage(game.c, "disable", error=True)
        game.place(STONE)
        dig(game, game.m, STONE, marker=version + " deny")
        game.c.expect("if block 3 64 1 stone")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "eula"):
        parser.add_argument("--" + name, required=True, type=Path)
    args = parser.parse_args()
    server = args.server.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="tuff-required-") as tmp:
        root = Path(tmp)
        packages = root / "packages"
        for version, mode in [("1.0.0", "deny"), ("1.1.0", "bad"), ("1.2.0", "deny"), ("2.0.0", "throw"),
                              ("2.1.0", "bad"), ("3.0.0", "allow"), ("4.0.0", "deny")]:
            build(packages, version, mode)
        for folder in (root / "missing", root / "live"):
            (folder / "plugins").mkdir(parents=True)
            shutil.copyfile(args.eula, folder / "eula.txt")
            (folder / "plugins.required").write_text(ID + "\n", encoding="ascii")
        missing(server, root / "missing")
        shutil.copytree(packages / "1.0.0", root / "live/plugins" / ID)
        exercise(server, root / "live", packages)
    print("PASS required guard: missing, veto, fault containment, rollback, recovery, release, restart")


if __name__ == "__main__":
    main()
