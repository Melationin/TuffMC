"""Verify activation failures, reverse teardown and callback scope via a live TUFF server."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from contextlib import ExitStack
import socket
import time

from live import Player, check, session

HERE = Path(__file__).resolve().parent


def make_fixture(folder, mode):
    plug = folder / "plugins" / ("test." + mode)
    plug.mkdir(parents=True)
    (plug / "plugin.toml").write_text(f"""[plugin]
schema = 1
id = "test.{mode}"
version = "1.0.0"
abi_major = 1
min_abi_minor = 1
requires = ["player.read@1", "world.read_loaded@1", "command@1"]
[library]
linux_x86_64 = "fixture.so"
[dependencies]
"demo.empty" = "1.0.0"
""")
    subprocess.run(["g++", "-std=c++20", "-fPIC", "-fvisibility=hidden", "-shared",
                    "-pthread", "-I", HERE.parent / "sdk/include", f'-DMODE="{mode}"',
                    HERE / "transaction.cpp", "-o", plug / "fixture.so"], check=True)


def run(server, folder):
    with session(server, folder) as (console, admin, guest):
        for mode, expected in [
            ("create", ["create"]), ("load", ["create", "load", "destroy"]),
            ("enable", ["create", "load", "enable", "destroy"]),
            ("conflict", ["create", "load", "enable", "destroy"]),
        ]:
            name = "test." + mode
            console.run("plugin load " + name, "PLUGIN ERROR load " + name, expect_error=True)
            actual = [line.split()[-1] for line in console.tail if f"FIXTURE {name} " in line]
            check(actual == expected, f"{mode}: {actual}")
            console.run("plugin list", "PLUGIN count=0 active=0 tasks=0")
            admin.suggest("inspec", set())
        console.run("plugin load test.good", "PLUGIN OK load test.good")
        console.run("plugin status 5", "PLUGIN OK load test.good")
        console.run("plugin list", "PLUGIN count=2 active=2 tasks=1")
        console.run("plugin disable demo.empty", "required by test.good", expect_error=True)
        for cycle in range(2):
            admin.commands({"inspect": "checked"})
            guest.commands(["inspect"], denied=True)
            console.run("plugin disable test.good", "PLUGIN OK disable test.good")
            console.run("plugin list", "PLUGIN count=2 active=1 tasks=0")
            console.run("plugin enable test.good", "PLUGIN OK enable test.good")
        admin.commands({"inspect": "checked"})
        console.run("plugin info test.good", "commands=1 tasks=1 permissionRevision=0")
        # Only this connection may receive its result. Reconnecting with
        # the same offline UUID does not restore an expired job subject.
        console.run(f"plugin permission {guest.uuid} test.good.inspect allow",
                    "PLUGIN OK permission")
        guest.suggest("plugi", set())
        guest.commands({"inspect job": "waiting"})
        guest.sock.shutdown(socket.SHUT_RDWR)
        deadline = time.monotonic() + 10
        while console.run("inspect", "checked|departed").group() != "departed":
            check(time.monotonic() < deadline, "guest still online")
        with ExitStack() as clients:
            again = Player(clients, admin.sock.getpeername()[1], "DemoGuest")
            check(again.uuid == guest.uuid, "unexpected reconnect identity")
            admin.suggest("plugi", set())  # Drain leave and join messages first.
            (folder / "resume.job").touch()
            deadline = time.monotonic() + 5
            while True:
                report = json.loads(console.run("plugin doctor", r"PLUGIN DOCTOR (\{.*\})$")[1])
                if report["stale"] == 1:
                    print("PASS player job discarded after reconnect")
                    break
                check(time.monotonic() < deadline, "player job reached a replacement session")
                time.sleep(0.01)
            admin.commands({"inspect": "checked"})
            for level in ("the_nether", "overworld"):
                console.run(f"execute in minecraft:{level} run tp DemoGuest 0 80 0",
                            "teleport.success|Teleported")
                again.suggest("plugi", set())
                console.run("inspect", "FIXTURE test.good " + level.removeprefix("the_"))
                check(console.run(None, "checked|bad snapshot").group() == "checked",
                      f"snapshot after entering {level}")
                print(level, list(console.tail)[-3:])
            console.step(1)
            console.run("plugin info test.good", "commands=1 tasks=2")
            check("FIXTURE test.good next" not in console.tail, "task ran in same step")
            console.run("tick sprint 3", "SPRINT ticks_per_second=|Sprint completed")
            check("FIXTURE test.good next" in console.tail, "nested task did not run")
            console.run("plugin disable test.good", "PLUGIN OK disable test.good")
            console.run("plugin info test.good", "generation=0 commands=0 tasks=0")
        console.run("deop DemoAdmin", "Made DemoAdmin no longer a server operator")
        saved_tick = console.clock()
    # Dependencies are activated automatically before the enabled consumer.
    (folder / "plugins.enabled").write_text("test.good\n")
    with session(server, folder) as (console, admin, guest):
        # Startup jobs can run before the console freezes the first step.
        pending = 2 if console.clock() > saved_tick else 1
        console.run("plugin list", f"PLUGIN count=2 active=2 tasks={pending}")
        admin.commands({"inspect": "checked"})
        console.run("plugin disable test.good", "PLUGIN OK disable test.good")
        console.run("plugin disable demo.empty", "PLUGIN OK disable demo.empty")


def main():
    parser = argparse.ArgumentParser()
    for name in ("server", "eula", "empty"):
        parser.add_argument("--" + name, required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="plugin-transaction-") as tmp:
        folder = Path(tmp)
        shutil.copyfile(args.eula, folder / "eula.txt")
        shutil.copytree(args.empty, folder / "plugins/demo.empty")
        for mode in ("create", "load", "enable", "conflict", "good"):
            make_fixture(folder, mode)
        run(args.server.resolve(), folder)
    print("PASS lifecycle failures, conflicts, dependencies, allowlist, reconnect, dimensions, sprint, nested jobs, handles, thread and reply scope")


if __name__ == "__main__":
    main()
