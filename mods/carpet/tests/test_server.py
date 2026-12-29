"""Smoke-test a compiled Carpet server in an in-memory world on loopback."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from threading import Timer


def exercise(proc):
    def send(commands):
        proc.stdin.write(commands)
        proc.stdin.flush()

    def wait_for(pattern):
        for line in proc.stdout:
            print(line, end="", flush=True)
            if "[FAIL]" in line or "Unknown or incomplete" in line:
                raise RuntimeError(line.rstrip())
            match = re.match(pattern, line)
            if match:
                return match
        raise RuntimeError(f"Server exited before {pattern!r}")

    wait_for("LISTENING")
    send(
        "carpet list\n"
        "player Helper spawn at 8.5 65 8.5 facing 0 0\n"
        "player Helper sneak\n"
        "carpet hopperCounters true\n"
        "setblock 2 65 2 minecraft:red_wool\n"
        "setblock 2 66 2 minecraft:hopper{Items:[{Slot:0b,id:\"minecraft:stone\",count:63}]}\n"
        "spawn mobcaps\n"
        "distance from 2 65 2 to 5 69 2\n"
        "info block 2 65 2\n"
        "profile health 20\n"
    )
    # The completed profile also gives the hopper time to transfer its stack.
    wait_for("Spawned Helper")
    wait_for("hopperCounters true")
    wait_for(r"Mobcaps minecraft:overworld chunks=289 monster=0/70 creature=0/10\b")
    wait_for(r" - Spherical: 5\.00$")
    wait_for(r" - Cylindrical: 3\.00$")
    wait_for(r" - Manhattan: 7\.0$")
    wait_for(r"Block info for minecraft:red_wool \(TUFF id \d+\):$")
    wait_for(" - Full block: true$")
    wait_for(" - Is liquid: false$")
    wait_for("Profiling next 20 full ticks")
    report = wait_for(
        r"Profile 20 ticks MSPT=(\d+\.\d+) p95=\d+\.\d+ max=\d+\.\d+ >50ms=\d+$"
    )
    phases = wait_for(
        r"All dimensions ms/tick blocks=(\d+\.\d+) fluids=(\d+\.\d+) chunks=(\d+\.\d+) "
        r"entities=(\d+\.\d+) blockEntities=(\d+\.\d+)$"
    )
    if float(report[1]) <= 0 or not any(map(float, phases.groups())):
        raise RuntimeError("Empty health profile")
    send("counter red\nplayer Helper stop\nplayer Helper kill\nstop\n")
    wait_for("Items for red .*total: 63,")
    wait_for(" - minecraft:stone: 63, .*/h$")
    wait_for("STOPPED")
    if proc.wait():
        raise RuntimeError(f"Server exited with status {proc.returncode}")


def main():
    server = Path(sys.argv[1]).resolve()
    assets = Path(__file__).resolve().parents[3] / "assets" / "protocol775"
    with tempfile.TemporaryDirectory() as scratch:
        with subprocess.Popen(
            [server, "--port", "0", "--bind", "127.0.0.1", "--ticks", "240",
             "--chunk", "0,0", "--assets", assets, "--no-tick-report"],
            cwd=scratch, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, encoding="utf-8"
        ) as proc:
            watchdog = Timer(28, proc.kill)
            watchdog.start()
            try:
                exercise(proc)
            finally:
                watchdog.cancel()
                if proc.poll() is None:
                    proc.kill()


if __name__ == "__main__":
    main()
