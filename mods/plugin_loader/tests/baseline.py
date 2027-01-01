"""Measure whole-server empty-world sprint costs. Supply a previously accepted test EULA."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time


def trial(name, server, eula, ticks):
    with tempfile.TemporaryDirectory(prefix="plugin-baseline-") as directory:
        root = Path(directory)
        shutil.copyfile(eula, root / "eula.txt")
        with socket.socket() as reserve:
            reserve.bind(("127.0.0.1", 0))
            port = reserve.getsockname()[1]
        (root / "server.properties").write_text(
            f"server-ip=127.0.0.1\nserver-port={port}\nlevel-type=minecraft:flat\n"
            "pause-when-empty-seconds=-1\nview-distance=3\nsimulation-distance=3\n"
            "online-mode=false\nlevel-seed=4901\ngenerate-structures=false\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("TUFF_")}
        mods = json.loads(subprocess.check_output(
            [server, "--list-mods", "--json"], cwd=root, env=env, text=True))
        ids = [m["id"] for m in mods["mods"]]
        expected = {"plain": [], "loader": ["tuff.plugin_loader"],
                    "combo": ["tuff.carpet", "tuff.servux", "tuff.plugin_loader"]}
        if sorted(ids) != sorted(expected[name]):
            raise RuntimeError(ids)
        start = time.monotonic()
        with subprocess.Popen([server, "--nogui"], cwd=root, env=env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              stdin=subprocess.PIPE) as p:
            log = []
            try:
                for line in p.stdout:
                    log.append(line.rstrip())
                    if "Done (" in line:
                        ready = time.monotonic()
                        print(f"tick sprint {ticks}", file=p.stdin, flush=True)
                    if "SPRINT ticks_per_second=" in line:
                        done = time.monotonic()
                        print("stop", file=p.stdin, flush=True)
                        break
                else:
                    raise RuntimeError(log[-12:])
                tail, _ = p.communicate(timeout=60)
                if p.returncode or "STOPPED" not in tail:
                    raise RuntimeError(tail[-500:])
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
        return dict(name=name, mods=ids, sha=hashlib.sha256(server.read_bytes()).hexdigest(),
                    start_ms=round((ready-start)*1000, 3), ticks=ticks, sprint=log[-1],
                    wall_us_per_tick=round((done-ready)*1e6/ticks, 3))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for k in ["plain", "loader", "combo", "eula"]:
        parser.add_argument("--" + k, type=Path, required=True)
    parser.add_argument("--ticks", type=int, default=3000)
    args = parser.parse_args()
    order = ["plain", "loader", "combo"]
    for i in range(3):
        for variant in order[i:] + order[:i]:
            print(json.dumps(trial(variant, getattr(args, variant).resolve(),
                                   args.eula, args.ticks)), flush=True)
