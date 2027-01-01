"""Protocol 775, dynamic plugin and real server. Isolates edits from veto and monitor."""
import argparse
from pathlib import Path
import shutil
import tempfile
from interaction import install
from live import check, session, string

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for arg in ("server", "eula"):
        parser.add_argument("--"+arg, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="pl-edits-") as tmp:
        root = Path(tmp)
        shutil.copyfile(args.eula, root/"eula.txt")
        install(root, "test.editor", Path(__file__).with_suffix(".cpp").read_text())
        with session(args.server.resolve(), root) as (console, admin, guest):
            console.run("tp DemoAdmin 3 64 3", "commands.teleport.success")
            console.step(4)
            admin.send(7, string("editprobe"))
            admin.suggest("plugi", set())
            check("edit-pass" in admin.messages, admin.messages[-5:])
    print("PASS editable spawn and damage, ordered edits, stale ID, validation, veto, monitor")
