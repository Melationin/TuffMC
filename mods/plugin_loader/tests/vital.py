"""Protocol 775, temporary world, real plugin and two offline players."""
import argparse
from pathlib import Path
import shutil
import tempfile

from interaction import install
from live import check, session, string


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("server", "eula"):
        parser.add_argument("--" + arg, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-vital-") as tmp:
        root = Path(tmp)
        shutil.copyfile(args.eula, root / "eula.txt")
        install(root, "test.vital", Path(__file__).with_suffix(".cpp").read_text())
        with session(args.server.resolve(), root) as (console, admin, guest):
            console.run("tp DemoAdmin 3 64 3", "commands.teleport.success")
            console.run("tp DemoGuest 5 64 3", "commands.teleport.success")
            console.step(4)
            console.run("gamerule keep_inventory true", "keep_inventory")
            console.run("gamemode survival DemoGuest", "commands.gamemode.success.other")
            admin.send(7, string("vitalprobe"))
            admin.suggest("plugi", set())
            check("vital-pass" in admin.messages, admin.messages[-5:])
    print("PASS healing, scaled ignition, totem consumption and veto on lethal damage")
