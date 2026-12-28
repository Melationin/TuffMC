"""Run from any directory. Each pair of rules gets a new loopback server."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from threading import Timer

assets = Path(__file__).resolve().parents[2] / "assets/protocol775"


def test(server, qc, limit):
    args = [server, "--port", "0", "--bind", "127.0.0.1", "--ticks", "240",
            "--chunk", "0,0", "--assets", assets, "--no-tick-report"]
    with tempfile.TemporaryDirectory() as scratch, subprocess.Popen(
        args, cwd=scratch, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, encoding="utf-8"
    ) as proc:
        timer = Timer(22, proc.kill)
        timer.start()
        try:
            def send(*cmds):
                proc.stdin.write("\n".join(cmds) + "\n")
                proc.stdin.flush()

            def wait(prefix):
                for line in proc.stdout:
                    if "[FAIL]" in line or "Unknown or incomplete" in line:
                        raise RuntimeError(line)
                    if line.startswith(prefix):
                        print(line.rstrip(), flush=True)
                        return line
                raise RuntimeError("Missing " + prefix)

            wait("LISTENING")
            send(f"carpet quasiConnectivity {qc}", f"carpet railPowerLimit {limit}")
            wait(f"quasiConnectivity {qc}")
            wait(f"railPowerLimit {limit}")
            # Source first, then placement and a guaranteed adjacent update.
            # Height +1 is direct power. +2/+3 require one/two QC steps.
            for h in (1, 2, 3):
                x = h * 4
                send(f"setblock {x} {65+h} 3 minecraft:redstone_block",
                     f"setblock {x} 65 3 minecraft:piston[facing=south]",
                     f"setblock {x} 65 2 minecraft:glass")
            # Straight track. The first rail alone touches the source.
            for x in range(1, 13):
                send(f"setblock {x} 64 11 minecraft:stone",
                     f"setblock {x} 65 11 minecraft:powered_rail[shape=east_west]")
            send("setblock 0 65 11 minecraft:redstone_block", "profile health 20")
            wait("All dimensions ms/tick")
            send(*(f"info block {x} 65 3" for x in (4, 8, 12)),
                 *(f"info block {x} 65 11" for x in range(1, 13)), "stop")

            def state(block, key):
                line = wait("Block info for minecraft:" + block + "[")
                return re.search(r"\b" + key + r"=(true|false)\b", line)[1] == "true"

            pistons = [state("piston", "extended") for _ in range(3)]
            rails = [state("powered_rail", "powered") for _ in range(12)]
            wait("STOPPED")
            print(f"QC {qc} extended={pistons} limit {limit} powered={rails}")
            return (proc.wait() == 0 and pistons == [True, qc >= 1, qc >= 2]
                    and rails == [x <= limit for x in range(1, 13)])
        finally:
            timer.cancel()
            if proc.poll() is None:
                proc.kill()


if __name__ == "__main__":
    server = Path(sys.argv[1]).resolve()
    results = [test(server, qc, limit) for qc, limit in ((0, 9), (1, 9), (2, 9), (1, 1), (1, 3))]
    if not all(results):
        raise SystemExit("FAIL " + str(results))
    print("PASS")
