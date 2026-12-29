"""Verify player commands and a real world restart in an isolated directory."""
from pathlib import Path
import argparse
import hashlib
import shutil
import subprocess
import tempfile
import threading
import time
import socket
import re


def exercise(folder, args, restart):
    server = args.server.resolve()
    proc = subprocess.Popen([server, "--nogui", "--assets", args.assets.resolve()],
                            cwd=folder, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, errors="replace")
    lines = []
    ready = threading.Event()

    def read():
        for line in proc.stdout:
            lines.append(line.rstrip())
            print(lines[-1], flush=True)
            if "Done (" in line:
                ready.set()
        ready.set()

    reader = threading.Thread(target=read, daemon=True)
    reader.start()

    def cmd(text, wait=0.17):
        print(">", text, flush=True)
        proc.stdin.write(text + "\n")
        proc.stdin.flush()
        time.sleep(wait)

    def menu(*patterns):
        start = len(lines)
        cmd("player Helper menu")
        for _ in range(60):
            for line in lines[start:]:
                if " slots=" in line:
                    if not all(re.search(p, line) for p in patterns):
                        raise RuntimeError((patterns, line))
                    return line
            time.sleep(0.05)
        raise RuntimeError("no menu")

    try:
        if not ready.wait(60) or proc.poll() is not None:
            raise RuntimeError("server not ready")
        exe = Path(f"/proc/{proc.pid}/exe")
        if not exe.samefile(server):
            raise RuntimeError("unexpected binary")
        print("server SHA256", hashlib.sha256(exe.read_bytes()).hexdigest())
        if not restart:
            cmd("fill 0 62 0 15 70 15 stone")
            cmd("fill 1 64 1 14 69 14 air")
        cmd("player Helper spawn at 4.5 64 4.5 facing 0 0 in minecraft:overworld in survival", 0.5)
        if not restart:
            cmd('setblock 4 65 7 chest{Items:[{Slot:0b,id:"minecraft:oak_log",count:3},{Slot:1b,id:"minecraft:emerald",count:5}]}')
            cmd("player Helper use")
            menu("minecraft:chest", "oak_log[*]3", "emerald[*]5")
            cmd("player Helper quickMove 0")
            cmd("player Helper quickMove 1")
            cmd("player Helper close")
            cmd("setblock 4 65 7 crafting_table")
            cmd("player Helper use")
            menu("crafting_table", r"\[45\]=minecraft:oak_log[*]3")
            cmd("player Helper click 45")
            cmd("player Helper click 1 right")
            cmd("player Helper quickMove 0")
            cmd("player Helper click 1 right")
            menu(r"cursor=minecraft:oak_log[*]1", r"\[1\]=minecraft:oak_log[*]1", "oak_planks[*]4")
            cmd("save-all flush", 1)
            menu("crafting_table", r"cursor=minecraft:oak_log[*]1")
        else:
            line = menu("inventory", "oak_log[*]2", "oak_planks[*]4", "emerald[*]5")
            if line.count("oak_planks") != 1:
                raise RuntimeError("preview duplicated")
            cmd('summon minecraft:villager 4.5 64 6.5 {Xp:1,VillagerData:{type:"minecraft:plains",profession:"minecraft:farmer",level:1},Offers:{Recipes:[{buy:{id:"minecraft:emerald",count:2},sell:{id:"minecraft:apple",count:3},uses:0,maxUses:1,xp:3}]}}')
            cmd("player Helper look at 4.5 64.9 6.5")
            cmd("player Helper use")
            menu("merchant", "emerald[*]2->minecraft:apple[*]3", "uses=0/1")
            cmd("player Helper selectTrade 0")
            menu(r"\[2\]=minecraft:apple[*]3")
            cmd("player Helper quickMove 2")
            menu("uses=1/1")
            cmd("player Helper close")
            menu("emerald[*]3", "apple[*]3")
            cmd("player Helper kill")
            cmd("player Helper spawn in survival")
            menu("inventory", "oak_log[*]2", "oak_planks[*]4", "emerald[*]3", "apple[*]3")
    finally:
        if proc.poll() is None:
            cmd("stop")
            try:
                proc.wait(timeout=35)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        reader.join(3)
    if proc.returncode or any("Carpet: cannot" in s or "[FAIL]" in s for s in lines):
        raise RuntimeError("server shutdown or persistence failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("server", "assets", "eula"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="tuff-menu-") as name:
        folder = Path(name)
        shutil.copyfile(args.eula, folder / "eula.txt")
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        (folder / "server.properties").write_text(f"""server-ip=127.0.0.1
server-port={port}
online-mode=false
view-distance=3
simulation-distance=3
spawn-protection=0
level-seed=314159
generate-structures=false
""")
        exercise(folder, args, False)
        exercise(folder, args, True)
        print("PASS live menu, autosave, restart, trade and respawn")


if __name__ == "__main__":
    main()
