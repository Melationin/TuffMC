"""Read-only TUFF Mixin planner for a bounded set of Ninja compile commands."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import tomllib

from rules import Problem, check, compose, declaration, select

SDK = Path(__file__).resolve().parent / "include"


def inside(root, path):
    check(isinstance(path, str) and not Path(path).is_absolute(), f"need a relative path: {path}")
    actual = (root / path).resolve()
    check(actual.is_relative_to(root) and actual.is_file(), f"invalid or external file: {path}")
    return actual


def packages(paths, target, root):
    mods = {}
    for path in sorted(paths):
        base = path.resolve()
        data = tomllib.loads(inside(base, "mod.toml").read_text(encoding="utf-8"))
        m, order = data.get("mod"), data.get("order", {})
        check(isinstance(m, dict) and isinstance(order, dict) and data.keys() <= {"mod", "order"},
              f"{base}: expected [mod] and optional [order]")
        check(m.keys() <= {"id", "version", "mixin_api", "targets", "engine_revision",
                           "sources", "mixins"} and order.keys() <= {"requires", "before", "after"},
              f"{base}: unknown manifest key")
        name = m.get("id")
        check(isinstance(name, str) and re.fullmatch(r"[A-Za-z0-9_][\w.-]*", name, re.ASCII)
              and name not in mods, f"invalid or duplicate mod id {name}")
        check(isinstance(m.get("version"), str) and m["version"] and type(m.get("mixin_api")) is int
              and m["mixin_api"] == 1, f"{name}: expected version and mixin_api=1")
        for key, values in [("targets", m.get("targets")), ("mixins", m.get("mixins")),
                            ("sources", m.get("sources", [])), *order.items()]:
            check(isinstance(values, list) and all(isinstance(v, str) and v for v in values)
                  and len(values) == len(set(values)), f"{name}: invalid {key} list")
        check(target in m["targets"] and m["mixins"], f"{name}: no mixins for {target}")
        if "engine_revision" in m:
            rev = subprocess.run(["git", "-C", root, "rev-parse", "HEAD"], capture_output=True, text=True)
            check(not rev.returncode and rev.stdout.strip() == m["engine_revision"],
                  f"{name}: cannot confirm engine revision {m['engine_revision']}")
        for item in m.get("sources", []):
            inside(base, item)
        mods[name] = dict(base=base, version=m["version"], order=order,
                          headers=[inside(base, s) for s in sorted(m["mixins"])])
    deps = {name: set() for name in mods}
    for name, mod in mods.items():
        order = mod["order"]
        missing = set(order.get("requires", [])) - mods.keys()
        check(not missing, f"{name}: missing dependencies {sorted(missing)}", "MX301")
        deps[name].update(set(order.get("after", [])) & mods.keys())
        deps[name].update(order.get("requires", []))
        for later in set(order.get("before", [])) & mods.keys():
            deps[later].add(name)
    result = {}
    while deps:
        ready = sorted(k for k, v in deps.items() if not v)
        if not ready:
            cycle, k = [], min(deps)
            while k not in cycle:
                cycle.append(k)
                k = min(deps[k])
            raise Problem("MX301: dependency cycle: " + " -> ".join(cycle[cycle.index(k):] + [k]))
        k = ready[0]
        result[k] = mods[k]
        del deps[k]
        for values in deps.values():
            values.discard(k)
    return result


def compile_flags(db, target, src, build, temp):
    prefix = f"CMakeFiles/{target}.dir/"
    rows = [row for row in db if row.get("output", "").startswith(prefix)
            and Path(row["file"]).resolve() == src]
    check(len(rows) == 1, f"{target} {src}: expected exactly one compile command", "MX101")
    row = rows[0]
    check(Path(row["directory"]).resolve() == build and "command" in row,
          "expected single-configuration Ninja database")
    command = shlex.split(row["command"])
    check(command[0] in ("/usr/bin/c++", "/usr/bin/g++") and
          command[-4:] == ["-o", row["output"], "-c", row["file"]],
          f"unreviewed driver or output arguments for {src}")
    flags = command[1:-4]
    if "-include" in flags:
        check(flags.count("-include") == 1, "multiple forced includes")
        pch = build / prefix / "cmake_pch.hxx"
        check(flags[-3:] == ["-Winvalid-pch", "-include", str(pch)] and b'"' not in pch.read_bytes(),
              "unexpected forced include or relative PCH include")
        text = temp / "analysis.hxx"
        text.write_bytes(pch.read_bytes())
        flags[-3:] = ["-include", str(text)]
    for flag in flags:
        check(flag in ("-O3", "-O2", "-g", "-std=c++20", "-Wall", "-Wextra", "-Wpedantic",
                       "-isystem", "-include") or flag.startswith(("-I/", "-D", "/")),
              f"unreviewed compilation option {flag}")
    return flags


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def plan(args, report):
    build, root = args.build.resolve(), args.root.resolve()
    mods = packages(args.mod, args.target, root)
    report["order"] = list(mods)
    report["versions"] = {k: m["version"] for k, m in mods.items()}
    files = [inside(root, f) for f in sorted(args.source)]
    check(len(set(files)) == len(files), "duplicate translation unit")
    db = json.loads((build / "compile_commands.json").read_bytes())
    with tempfile.TemporaryDirectory() as directory:
        profiles = [compile_flags(db, args.target, f, build, Path(directory)) for f in files]
        check(all(p == profiles[0] for p in profiles), "split translation units by compile profile")
        flags = [*profiles[0], "-resource-dir=" + str(args.resource_dir.resolve())]

        def scan(mode, f, extra=()):
            run = subprocess.run([args.scanner.resolve(), mode, f, *flags, *extra], cwd=build,
                                 capture_output=True, text=True)
            check(run.returncode == 0, f"{f}: {run.stderr.strip()}", "MX201")
            if run.stderr:
                print(run.stderr, file=sys.stderr, end="")
            return json.loads(run.stdout)

        rules, records_by_name = {}, {}
        for name, mod in mods.items():
            for header in mod["headers"]:
                rel = str(header.relative_to(mod["base"]))
                records = scan("handlers", header, ["-I" + str(SDK), "-I" + str(mod["base"])])
                check(records, f"{name}: no markers in {rel}")
                for record in records:
                    record["header"] = f"{name}/{rel}"
                    try:
                        rule = declaration(record, name)
                    except ValueError as e:
                        raise Problem(f"{record['header']}:{record['line']}: {e}") from e
                    check(rule["id"] not in rules, f"duplicate injection {rule['id']}", "MX301")
                    current = (record["header"], record["definition"])
                    old, first = records_by_name.setdefault(record["record"], (current, rule["id"]))
                    check(old == current,
                          f"duplicate record {record['record']}: {first} {old} vs {rule['id']} {current}",
                          "MX301")
                    rules[rule["id"]] = rule
        functions = []
        report["sources"] = {}
        for src in files:
            rel = src.relative_to(root).as_posix()
            report["sources"][rel] = digest(src)
            functions.extend(dict(fn, file=rel) for fn in scan("target", src))
            check(digest(src) == report["sources"][rel], f"changed during scan: {src}")
    bindings = []
    report["matches"] = {}
    rank = {name: i for i, name in enumerate(mods)}
    for key in sorted(rules, key=lambda k: (rank[k.split("#")[0]], k)):
        rule = rules[key]
        try:
            fn, nodes, stats = select(rule, functions)
        except Problem as e:
            h = rule["handler"]
            raise Problem(f"{key} ({h['header']}:{h['line']}): {e}") from e
        report["matches"][key] = stats
        bindings.extend((rule, fn, n) for n in nodes)
        if rule["phase"] in ("redirect", "overwrite"):
            report["warnings"].append(f"{key}: discouraged exclusive edit, conflict analysis only")
    report["sites"] = compose(bindings)
    report["ok"] = True


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for option in ("build", "scanner", "resource-dir"):
        cli.add_argument("--" + option, required=True, type=Path)
    cli.add_argument("--root", type=Path, default=Path.cwd())
    cli.add_argument("--target", default="tuff_core")
    cli.add_argument("--source", action="append", required=True)
    cli.add_argument("--mod", action="append", type=Path, required=True)
    args = cli.parse_args()
    report = dict(ok=False, mode="plan", target=args.target, warnings=[])
    try:
        plan(args, report)
    except (ValueError, OSError, KeyError) as error:
        report["error"] = str(error)
    print(json.dumps(report, indent=2, ensure_ascii=False, sort_keys=True))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
