"""PL-047..060 native plugin operations on disposable Linux servers."""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import resource
import shutil
import signal
import socket
import subprocess
import tempfile
import time

from live import Console, check

HERE = Path(__file__).resolve().parent
DIAMOND = {"base": (), "left": ("base",), "right": ("base",), "top": ("left", "right")}
V1 = "1.0.0"
BAD = "1.1.0"
V2 = "2.0.0"
CYCLES = 20


def plugin(report, role, **expected):
    name = "test." + role
    rows = [row for row in report["plugins"] if row["id"] == name]
    check(len(rows) == 1, f"missing or repeated {name}: {report}")
    row = rows[0]
    for key, value in expected.items():
        check(row[key] == value, f"{name} expected {key}={value}: {row}")
    return row


def validate(report):
    def counters(obj, names):
        for name in names.split():
            check(type(obj[name]) is int and obj[name] >= 0, f"bad {name}: {obj}")

    counters(report, "quarantined stale mappings bytes")
    check(isinstance(report["plugins"], list), report)
    ids = set()
    for row in report["plugins"]:
        check(isinstance(row["id"], str) and row["id"] not in ids, row)
        ids.add(row["id"])
        check(isinstance(row["version"], str) and type(row["active"]) is bool and
              type(row["blocked"]) is bool, row)
        counters(row, "generation pending listeners services tasks commands calls faults slow max_us")
        if row["active"]:
            check(row["generation"] > 0, row)
    check(report["mappings"] >= len(ids) and report["bytes"] > 0, report)


def fixture(root, role, version=V1):
    package = root / ("test." + role)
    package.mkdir(parents=True)
    manifest = f"""[plugin]
schema = 1
id = "test.{role}"
version = "{version}"
abi_major = 1
min_abi_minor = 1
requires = ["command@1", "log@1", "world.read_loaded@1"]
[library]
linux_x86_64 = "fixture.so"
"""
    if role in DIAMOND:
        manifest += "[dependencies]\n"
        for dep in DIAMOND[role]:
            manifest += f'"test.{dep}" = "1.0.0"\n'
    if role == "client":
        manifest += '[optional_dependencies]\n"test.source" = ">=1.0.0 <3.0.0"\n'
    (package / "plugin.toml").write_text(manifest)
    subprocess.run(["g++", "-std=c++20", "-fPIC", "-fvisibility=hidden", "-shared",
                    "-pthread", "-I", HERE.parent / "sdk/include", f'-DROLE="{role}"',
                    f'-DVERSION="{version}"', HERE / "ops_fixture.cpp",
                    "-o", package / "fixture.so"], check=True)


def prepare(folder):
    for role in (*DIAMOND, "queue", "timeout", "source", "client", "bad"):
        fixture(folder / "plugins", role)
    for version in (BAD, V2):
        fixture(folder / version, "source", version)


def marker(role, event, version=V1):
    return re.escape(f"OPS test.{role} {version} {event} ") + r"(\d+)$"


class Ops(Console):
    def __init__(self, proc):
        super().__init__(proc)
        # Preserve markers even if a worker printed before the management ACK.
        self.tail = []
        self.latency = []

    def run(self, command, pattern, timeout=15, expect_error=False):
        start = time.monotonic()
        result = super().run(command, pattern, timeout, expect_error)
        if command:
            self.latency.append(((time.monotonic() - start) * 1000, command))
        return result

    def manage(self, verb, role, error=False):
        request = f"{verb} test.{role}"
        status = "ERROR" if error else "OK"
        start = len(self.tail)
        result = self.run("plugin " + request, "PLUGIN " + status + " " + re.escape(request) +
                          r"\b.*$", expect_error=error)
        if verb == "replace":
            ids = [m[1] for line in self.tail[start:]
                   if (m := re.search(r"PLUGIN QUEUED (\d+)", line))]
            check(len(ids) == 1, f"expected one request number for {request}")
            self.run("plugin status " + ids[0], re.escape(result.group()) + "$",
                     expect_error=error)

    def seen(self, start, role, event, version=V1):
        pattern = marker(role, event, version)
        for line in self.tail[start:]:
            if match := re.search(pattern, line):
                return int(match[1])
        return int(self.run(None, pattern)[1])

    def doctor(self, phase):
        raw = self.run("plugin doctor", r"PLUGIN DOCTOR (\{.*\})$")[1]
        report = json.loads(raw)
        validate(report)
        status = Path(f"/proc/{self.proc.pid}/status").read_text()
        rss = re.search(r"VmRSS:\s+(\d+) kB", status)[1]
        threads = re.search(r"Threads:\s+(\d+)", status)[1]
        print(f"{phase} rss_kib={rss} threads={threads} doctor={raw}", flush=True)
        return report

    def finish(self):
        self.reader.join(timeout=5)
        check(not self.reader.is_alive(), "server output did not close")
        while not self.lines.empty():
            line = self.lines.get_nowait()
            if line is not None:
                self.tail.append(line)
        for line in self.tail:
            check(not re.search(r"OPS test\.\w+ \S+ FAIL ", line), line)
        ms, command = max(self.latency)
        print(f"worst console response after startup {ms:.2f} ms ({command})", flush=True)


@contextmanager
def server_process(server, eula, folder):
    shutil.copyfile(eula, folder / "eula.txt")
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    (folder / "server.properties").write_text(f"""server-ip=127.0.0.1
server-port={port}
online-mode=false
pause-when-empty-seconds=0
view-distance=3
simulation-distance=3
level-seed=314159
generate-structures=false
level-type=minecraft:flat
generator-settings={{"layers":[{{"block":"minecraft:stone","height":64}}],"biome":"minecraft:plains"}}
""")
    env = {k: v for k, v in os.environ.items()
           if not k.startswith("TUFF_") or k in ("TUFF_ASSETS_DIR", "TUFF_PATHS_ASSETS")}
    with subprocess.Popen([server, "--nogui"], cwd=folder, env=env, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                          encoding="utf-8", errors="replace") as proc:
        c = Ops(proc)
        try:
            resource.prlimit(proc.pid, resource.RLIMIT_CORE, (0, 0))
            c.run(None, r"Done \(", 120)
            c.run("tick freeze", "The game is frozen")
            yield c
        except Exception:
            print("\n".join(c.tail[-80:]), flush=True)
            raise
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            c.reader.join(timeout=3)


def backlog(c):
    c.manage("load", "queue")
    start = len(c.tail)
    check(int(c.run("opsqueue fill", marker("queue", "accepted"))[1]) == 16, "quota")
    c.seen(start, "queue", "running")
    busy = c.doctor("saturated")
    plugin(busy, "queue", active=True, pending=16, commands=1)
    plugin(busy, "client", active=True, pending=0, listeners=1)
    # A second owner must receive a copied payload on the main thread even
    # while one worker is blocked and its owner's entire quota is occupied.
    token = int(c.run("opsclient echo", marker("client", "submitted"))[1])
    check(token and c.seen(start, "client", "done") == token, "wrong completion")
    c.run("opsqueue cancel", marker("queue", "revoked"))
    c.seen(start, "queue", "cancelled")
    c.seen(start, "queue", "returned")
    c.manage("disable", "queue")
    check(sum("OPS test.queue 1.0.0 running " in line for line in c.tail[start:]) == 1,
          "a queued job ran during cancellation")
    drained = c.doctor("drained")
    plugin(drained, "queue", active=False, pending=0, commands=0, tasks=0)
    plugin(drained, "client", active=True, pending=0, faults=0)
    check(drained["stale"] > busy["stale"], "cancelled result not discarded")
    for _ in range(CYCLES):
        c.manage("enable", "queue")
        c.manage("disable", "queue")
    cycled = c.doctor("cycled")
    plugin(cycled, "queue", active=False, pending=0, commands=0)
    for field in ("mappings", "bytes", "quarantined"):
        check(cycled[field] == drained[field], f"{field} grew on re-enable")


def replacement(c, folder):
    c.run("opsclient missing", marker("client", "missing"))
    c.manage("load", "source")
    first = int(c.run("opsclient find", marker("client", "proxy"))[1])
    c.run("opsclient call", re.escape(V1) + "$")
    initial = c.doctor("original")
    old = plugin(initial, "source", active=True, version=V1, services=1, commands=1)
    updates = folder / "plugin-updates"
    updates.mkdir(exist_ok=True)
    target = updates / "test.source"
    start = len(c.tail)
    (folder / BAD / "test.source").rename(target)
    c.manage("replace", "source", error=True)
    c.seen(start, "source", "reject", BAD)
    c.seen(start, "source", "destroy", BAD)
    c.run("opssource version", re.escape(V1) + "$")
    c.run("opsclient call", re.escape(V1) + "$")
    check(not any("OPS test.client 1.0.0 lost " in line or
                  "OPS test.source 1.0.0 disable " in line for line in c.tail[start:]),
          "failed candidate displaced live provider")
    rollback = c.doctor("rollback")
    plugin(rollback, "source", active=True, version=V1, generation=old["generation"],
           services=1, commands=1)
    if target.exists():
        target.rename(folder / "rejected")
    (folder / V2 / "test.source").rename(target)
    start = len(c.tail)
    c.manage("replace", "source")
    check(c.seen(start, "client", "lost") == first, "wrong replacement notification")
    c.run("opsclient stale", marker("client", "stale"))
    c.run("opssource version", re.escape(V2) + "$")
    second = int(c.run("opsclient find", marker("client", "proxy"))[1])
    check(first != second, "proxy reused after upgrade")
    c.run("opsclient call", re.escape(V2) + "$")
    upgraded = c.doctor("upgraded")
    new = plugin(upgraded, "source", active=True, version=V2, services=1, commands=1)
    check(new["generation"] != old["generation"], "old generation survived replacement")
    check(upgraded["mappings"] > rollback["mappings"] and upgraded["bytes"] > rollback["bytes"],
          "candidate image missing from resident totals")
    start = len(c.tail)
    c.manage("disable", "source")
    check(c.seen(start, "client", "lost") == second, "wrong disable notification")
    c.run("opsclient stale", marker("client", "stale"))
    c.run("opsclient missing", marker("client", "missing"))


def failures(c, folder):
    c.manage("load", "bad")
    c.run("opsbad slow", marker("bad", "slow"))
    slow = c.doctor("slow")
    plugin(slow, "source", active=False, services=0, commands=0)
    row = plugin(slow, "bad", active=True)
    check(row["calls"] and row["slow"] and row["max_us"] >= 75000, row)
    start = len(c.tail)
    c.run("opsbad throw", marker("bad", "throw"))
    c.seen(start, "bad", "destroy")
    fault = c.doctor("fault")
    failed = plugin(fault, "bad", active=False, commands=0, tasks=0, services=0)
    check(failed["faults"] > row["faults"], "command exception not counted")
    c.manage("load", "timeout")
    c.run("opstimeout hold", marker("timeout", "running"))
    running = c.doctor("held")
    original = plugin(running, "timeout", active=True, pending=1, commands=1)
    check(running["quarantined"] == 0, running)
    start = len(c.tail)
    c.run("plugin disable test.timeout", r"PLUGIN (OK|ERROR) disable test\.timeout\b",
          timeout=5, expect_error=True)
    c.seen(start, "timeout", "cancelled")
    isolated = c.doctor("quarantined")
    check(isolated["quarantined"] == 1, isolated)
    plugin(isolated, "timeout", active=False, commands=0)
    c.manage("enable", "timeout", error=True)
    denied = c.doctor("denied")
    check(denied["quarantined"] == 1, denied)
    rejected = plugin(denied, "timeout", active=False, commands=0)
    check(rejected["generation"] == plugin(isolated, "timeout")["generation"], rejected)
    c.run("opsclient version", re.escape(V1) + "$")
    check(not any("OPS test.timeout 1.0.0 " + event in line
                  for line in c.tail[start:] for event in ("destroy", "disable", "returned", "enabled")),
          "live worker lease lost during timeout")
    (folder / "ops.release").touch()
    c.seen(start, "timeout", "returned")
    # Worker return precedes lease removal; allow a main-thread boundary to reap it.
    deadline = time.monotonic() + 5
    while True:
        released = c.doctor("released")
        if not released["quarantined"]:
            break
        check(time.monotonic() < deadline, "completed lease still quarantined")
        time.sleep(0.05)
    plugin(released, "timeout", active=False, pending=0)
    check(released["stale"] > running["stale"], "late result not discarded")
    c.manage("enable", "timeout")
    renewed = plugin(c.doctor("renewed"), "timeout", active=True, pending=0, commands=1)
    check(renewed["generation"] != original["generation"], "reused isolated generation")
    c.run("opstimeout version", re.escape(V1) + "$")
    c.manage("disable", "timeout")


def shutdown(c):
    c.manage("load", "top")
    c.manage("disable", "base", error=True)
    c.manage("enable", "queue")
    c.run("opsqueue hold", marker("queue", "running"))
    stopping = c.doctor("stopping")
    plugin(stopping, "queue", active=True, pending=1)
    for role in DIAMOND:
        plugin(stopping, role, active=True)
    start = len(c.tail)
    print("stop", file=c.proc.stdin, flush=True)
    check(c.proc.wait(timeout=60) == 0, f"unclean stop: {c.proc.returncode}")
    c.finish()

    def positions(role, event, version=V1, since=0):
        pattern = marker(role, event, version)
        return [i for i, line in enumerate(c.tail) if i >= since and re.search(pattern, line)]

    def once(role, event):
        lines = positions(role, event, since=start)
        check(len(lines) == 1, f"shutdown {role} {event}: {lines}")
        return lines[0]

    check(once("queue", "cancelled") < once("queue", "returned") < once("queue", "disable"),
          "shutdown did not drain cooperative worker")
    for role, deps in DIAMOND.items():
        check(once(role, "disable") < once(role, "destroy"), role)
        for dep in deps:
            check(once(role, "destroy") < once(dep, "disable"), f"dependency {role}->{dep}")
    for role, version, count in [("queue", V1, CYCLES + 2), ("client", V1, 1), ("bad", V1, 1),
                                 ("source", V1, 1), ("source", V2, 1), ("source", BAD, 0)]:
        check(len(positions(role, "disable", version)) == count and
              len(positions(role, "destroy", version)) == max(1, count),
              f"unexpected teardown {role} {version}")
    check(len(positions("client", "lost")) == 2 and len(positions("client", "done")) == 1,
          "duplicate service notification or completion")


def main():
    parser = argparse.ArgumentParser()
    for name in ("server", "eula"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    server = args.server.resolve()
    with tempfile.TemporaryDirectory(prefix="plugin-ops-") as tmp:
        root = Path(tmp)
        crash = root / "crash"
        fixture(crash / "plugins", "crash")
        with server_process(server, args.eula, crash) as c:
            c.manage("load", "crash")
            c.run("opscrash crash", marker("crash", "abort"))
            check(c.proc.wait(timeout=15) == -signal.SIGABRT, "expected isolated SIGABRT")
            c.finish()
        normal = root / "normal"
        prepare(normal)
        with server_process(server, args.eula, normal) as c:
            c.manage("load", "client")
            backlog(c)
            replacement(c, normal)
            failures(c, normal)
            shutdown(c)
    print("PASS isolated crash, quotas, cancellation, completion, proxy revocation, "
          "replacement, fault containment, drain timeout, reverse shutdown")


if __name__ == "__main__":
    main()
