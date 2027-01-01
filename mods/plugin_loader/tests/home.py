"""A non-operator saves a home, rejoins after restart, and receives a real teleport."""
import argparse
import shutil
import struct
import tempfile
from pathlib import Path
from live import session, check, string, number, read

parser = argparse.ArgumentParser()
for option in ("server", "eula", "plugin"):
    parser.add_argument("--"+option, type=Path, required=True)
args = parser.parse_args()
with tempfile.TemporaryDirectory(prefix="pl-home-") as tmp:
    root = Path(tmp)
    shutil.copyfile(args.eula, root/"eula.txt")
    shutil.copytree(args.plugin, root/"plugins/demo.home")
    (root/"plugins.enabled").write_text("demo.home\n")
    for save in (True, False):
        with session(args.server.resolve(), root) as (console,admin,guest):
            x = 3.5 if save else 6.5
            console.run(f"tp DemoGuest {x} 64 3.5","commands.teleport.success")
            console.step(5)
            guest.suggest("plugi", set())
            arrivals = []
            original = guest.packet
            def capture():
                k, body = original()
                if k == 72:
                    offset = body.tell()
                    number(body)
                    arrivals.append(struct.unpack(">ddd",read(body,24)))
                    body.seek(offset)
                return k, body
            guest.packet = capture
            guest.send(7, string("sethome" if save else "home"))
            guest.suggest("plugi", set())
            check(("Home saved." if save else "Welcome home.") in guest.messages, guest.messages[-3:])
            if not save:
                check(arrivals == [(3.5,64,3.5)], arrivals)
            console.run("deop DemoAdmin", "no longer a server operator")
print("PASS demo.home restart and player teleport")
