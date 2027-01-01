"""M0 black-box checks for a plugin_loader build of tuff_server."""

import argparse
from collections import deque
import json
import os
from pathlib import Path
import queue
import re
import shutil
import socket
import subprocess
import tempfile
import threading
import time


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def early_exits(server, folder, env, trace):
    def run(expected, *args):
        result = subprocess.run([server, *args], cwd=folder, env=env, timeout=20,
                                stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, encoding="utf-8", errors="replace")
        check(result.returncode == expected,
              f"{args} exited {result.returncode}: {result.stdout}{result.stderr}")
        check(not trace.exists() or not trace.stat().st_size,
              f"{args} emitted lifecycle events")
        return result

    manifest = json.loads(run(0, "--list-mods", "--json").stdout)
    ids = [mod["id"] for mod in manifest["mods"]]
    check(manifest["schema_version"] == 1 and ids.count("tuff.plugin_loader") == 1,
          f"unexpected compiled mods: {ids}")
    (folder / "eula.txt").write_text("eula=false\n", encoding="ascii")
    denied = run(1, "--nogui")
    check("eula.txt" in denied.stdout and "Done (" not in denied.stdout,
          f"expected EULA refusal: {denied.stdout}{denied.stderr}")


def exercise(proc, trace):
    lines = queue.Queue()
    recent = deque(maxlen=30)

    def reader():
        for line in proc.stdout:
            lines.put(line.rstrip())
        lines.put(None)

    threading.Thread(target=reader, daemon=True).start()

    def expect(pattern, timeout=10):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                line = lines.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty:
                break
            if line is None:
                break
            recent.append(line)
            match = re.search(pattern, line)
            if match:
                return match
            if "[FAIL]" in line or "Unknown or incomplete command" in line:
                break
        raise RuntimeError(f"expected {pattern}, exit={proc.poll()}\n" + "\n".join(recent))

    def command(text):
        print(text, file=proc.stdin, flush=True)

    def game_time():
        command("time query gametime")
        return int(expect(r"The game time is (\d+) tick\(s\)").group(1))

    def events():
        # The writer may be appending another boundary. Only read complete lines.
        data = trace.read_bytes()
        return data[:data.rfind(b"\n") + 1].splitlines()

    def frozen_at(target):
        before = events()
        # Allow several 20 Hz slots without sending any console commands.
        deadline = time.monotonic() + 5
        time.sleep(0.3)
        after = events()
        while after.count(b"boundary") < before.count(b"boundary") + 2:
            check(time.monotonic() < deadline, "no management boundaries while frozen")
            time.sleep(0.05)
            after = events()
        actual = game_time()
        steps = after.count(b"step")
        check(actual == target == steps,
              f"frozen target={target}, gametime={actual}, trace steps={steps}")

    dimensions = int(expect(r"TICKETED_DIMENSIONS count=(\d+)", 120).group(1))
    check(dimensions >= 2, f"need multiple loaded dimensions, got {dimensions}")
    expect(r"Done \(", 120)
    check(trace.exists() and events()[:1] == [b"start"], "missing start at readiness")

    # The new world's gameTime starts at zero and advances once per global step.
    initial = game_time()
    deadline = time.monotonic() + 10
    while game_time() < initial + 3:
        check(time.monotonic() < deadline, "game time did not advance normally")
        time.sleep(0.05)
    command("tick freeze")
    expect("The game is frozen")
    target = game_time()
    frozen_at(target)
    normal = target
    for count in (1, 5):
        command(f"tick step {count}")
        expect(rf"Stepping {count} tick\(s\)")
        target += count
        deadline = time.monotonic() + 10
        while True:
            actual = game_time()
            if actual == target:
                break
            check(actual < target and time.monotonic() < deadline,
                  f"tick step {count}: expected {target}, got {actual}")
            time.sleep(0.05)
        frozen_at(target)

    check(b"stop" not in events(), "premature stop")
    command("stop")
    check(proc.wait(timeout=60) == 0, f"shutdown exited {proc.returncode}")
    log = trace.read_bytes().splitlines()
    check(log[:2] == [b"start", b"boundary"] and log[-1:] == [b"stop"]
          and set(log[1:-1]) <= {b"boundary", b"step"}
          and log.count(b"step") == target, f"invalid lifecycle: {log[-40:]}")
    print(f"PASS dimensions={dimensions} normal={normal} stepped=1+5 "
          f"steps={target} boundaries={log.count(b'boundary')} start=1 stop=1")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--eula", type=Path, required=True)
    args = parser.parse_args()
    server = args.server.resolve(strict=True)
    eula = args.eula.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="tuff-lifecycle-") as directory:
        folder = Path(directory).resolve()
        trace = folder / "lifecycle.log"
        # Do not inherit automatic EULA acceptance, world paths or bind overrides.
        env = {k: v for k, v in os.environ.items()
               if not k.startswith("TUFF_") or k in ("TUFF_ASSETS_DIR", "TUFF_PATHS_ASSETS")}
        env["TUFF_PLUGIN_TRACE"] = str(trace)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        (folder / "server.properties").write_text(f"""server-ip=127.0.0.1
server-port={port}
online-mode=false
pause-when-empty-seconds=0
view-distance=3
simulation-distance=3
generate-structures=false
level-type=minecraft:flat
generator-settings={{"layers":[{{"block":"minecraft:air","height":1}}],"biome":"minecraft:the_void"}}
""", encoding="ascii")
        early_exits(server, folder, env, trace)
        shutil.copyfile(eula, folder / "eula.txt")
        with subprocess.Popen([server, "--nogui"], cwd=folder, env=env,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                              errors="replace") as proc:
            try:
                exercise(proc, trace)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()


if __name__ == "__main__":
    main()
