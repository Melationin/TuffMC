"""TUFF Mixin planner and opt-in generator for a bounded set of Ninja compile commands."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import hashlib
import json
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tomllib

from emit import generate, publish
from metadata import catalog, translation_unit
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
        check(m["version"].isprintable() and len(m["version"]) <= 128,
              f"{name}: version must be printable and at most 128 characters")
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
        mods[name] = dict(base=base, version=m["version"], api=m["mixin_api"],
                          order=order, sources=m.get("sources"),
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


def compile_flags(db, target, src, build, temp, mapped=None):
    prefix = f"CMakeFiles/{target}.dir/"
    rows = [row for row in db if row.get("output", "").startswith(prefix)
            and Path(row["file"]).resolve() == (mapped or src)]
    check(len(rows) == 1, f"{target} {src}: expected exactly one compile command", "MX101")
    row = rows[0]
    check(Path(row["directory"]).resolve() == build and "command" in row,
          "expected single-configuration Ninja database")
    command = shlex.split(row["command"])
    check(command[0] in ("/usr/bin/c++", "/usr/bin/g++") and
          command[-4:] == ["-o", row["output"], "-c", row["file"]],
          f"unreviewed driver or output arguments for {src}")
    flags = command[1:-4]
    if mapped:
        quote = "-iquote" + str(src.parent)
        check(flags.count(quote) == 1, f"missing original quote search path for {src}")
        flags.remove(quote)
    if "-include" in flags:
        check(flags.count("-include") == 1, "multiple forced includes")
        pch = build / prefix / "cmake_pch.hxx"
        check(flags[-3:] == ["-Winvalid-pch", "-include", str(pch)] and b'"' not in pch.read_bytes(),
              "unexpected forced include or relative PCH include")
        # Stable path for line markers, distinct copies for concurrent profiles.
        data = pch.read_bytes()
        text = temp / (hashlib.sha256(data).hexdigest() + ".hxx")
        publish(text, data)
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
    check(re.fullmatch(r"[A-Za-z0-9_]+", args.target), "invalid target name")
    destination = build / "tuff-mixin" / args.target
    check(not args.mapped or args.emit, "--mapped requires --emit")
    if args.emit:
        check(not any(mod["sources"] for mod in mods.values()),
              "only header-defined Mods can be emitted", "MX201")
        check(all(f.suffix == ".cpp" and not f.is_relative_to(destination) for f in files),
              "emit needs original .cpp inputs", "MX201")
    cache = destination / "scan-cache"
    scanner = args.scanner.resolve()
    identity = digest(scanner)
    diagnostics, hits = {}, {}
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        profiles = [compile_flags(db, args.target, f, build, cache / "includes",
                                  destination / f.relative_to(root) if args.mapped else None)
                    for f in files]
        check(all(p == profiles[0] for p in profiles), "split translation units by compile profile")
        mapped = [*profiles[0], "-resource-dir=" + str(args.resource_dir.resolve())]
        includes = ["-I" + str(SDK)] + ["-I" + str(m["base"]) for m in mods.values()]
        # CMake prepends source-private include paths on the generated TU.
        # Do not let these paths shadow engine headers when selecting sites.
        flags = [f for f in mapped if f not in includes] if args.mapped else mapped
        verification = mapped if args.mapped else [*flags, *includes]

        def scan(mode, f, extra=(), content=None):
            profile = verification if mode == "verify" else flags
            def invoke(*options):
                return subprocess.run([scanner, mode, f, *options, *profile, *extra],
                                      cwd=build, capture_output=True, input=content)

            # Re-preprocess even on hits. This catches new shadow headers,
            # __has_include changes and transitive edits with preserved mtimes.
            entry = None
            if not args.no_cache:
                fingerprint = invoke("--fingerprint")
                if not fingerprint.returncode and re.fullmatch(rb"[0-9a-fA-F]{64}", fingerprint.stdout):
                    slot = hashlib.sha256(json.dumps([mode, str(f)]).encode()).hexdigest()
                    entry = cache / (slot + ".json")
                    key = hashlib.sha256(json.dumps([
                        identity, mode, str(f), profile, extra, fingerprint.stdout.decode(),
                        digest(f) if content is None else hashlib.sha256(content).hexdigest()
                    ]).encode()).hexdigest()
                    try:
                        saved, checksum, payload = entry.read_bytes().split(b"\n", 2)
                        if saved == key.encode() and hashlib.sha256(payload).hexdigest().encode() == checksum:
                            cached = json.loads(payload)
                            hits[mode, f] = True
                            return cached
                    except (OSError, ValueError):
                        pass
            run = invoke()
            message = run.stderr.decode(errors="replace")
            check(run.returncode == 0, f"{f}: {message.strip()}",
                  "MX401" if mode == "verify" else "MX201")
            if message:
                diagnostics[mode, str(f)] = message
            records = json.loads(run.stdout)
            if entry is not None:
                checksum = hashlib.sha256(run.stdout).hexdigest()
                publish(entry, f"{key}\n{checksum}\n".encode() + run.stdout)
            return records

        # Submit independent units together. Consume futures in declaration
        # order so worker completion never decides conflicts or diagnostics.
        report["sources"] = {str(f.relative_to(root)): digest(f) for f in files}
        headers = {(name, h): pool.submit(scan, "handlers", h, ["-I" + str(SDK), "-I" + str(m["base"])])
                   for name, m in mods.items() for h in m["headers"]}
        targets = {f: pool.submit(scan, "target", f) for f in files}
        rules, records_by_name = {}, {}
        for name, mod in mods.items():
            for header in mod["headers"]:
                rel = str(header.relative_to(mod["base"]))
                records = headers[name, header].result()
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
        for src in files:
            rel = src.relative_to(root).as_posix()
            functions.extend(dict(fn, file=rel) for fn in targets[src].result())
            check(digest(src) == report["sources"][rel], f"changed during scan: {src}")
        resolve(rules, functions, mods, report)
        if args.emit:
            generate(root, destination, files, mods, functions, rules, report,
                     lambda path, text: scan("verify", path, content=text), pool.map)
    if args.mapped:
        print(f"Mixin scan cache: {len(hits)}/{len(headers) + 2 * len(files)} hits, "
              f"jobs={args.jobs}", file=sys.stderr)
    for key in sorted(diagnostics):
        print(diagnostics[key], file=sys.stderr, end="")
    report["ok"] = True
    if args.emit:
        report["manifest"] = catalog(mods, report)
        publish(destination / "compiled_mods.cpp", translation_unit(report["manifest"]))
        publish(destination / "report.json", json.dumps(report, sort_keys=True, indent=2).encode())


def resolve(rules, functions, mods, report):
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
    for rule, fn, _ in bindings:
        if rule["cancellable"]:
            peers = sorted({r["id"] for r, f, _ in bindings if f is fn and r is not rule})
            warning = (f"{rule['id']}: cancellation exits {fn['signature']} immediately, "
                       "skipping remaining handlers and return modifiers")
            if peers:
                warning += ". Other injections in this function: " + ", ".join(peers)
            if warning not in report["warnings"]:
                report["warnings"].append(warning)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for option in ("build", "scanner", "resource-dir"):
        cli.add_argument("--" + option, required=True, type=Path)
    cli.add_argument("--root", type=Path, default=Path.cwd())
    cli.add_argument("--target", default="tuff_core")
    cli.add_argument("--source", action="append", required=True)
    cli.add_argument("--mod", action="append", type=Path, required=True)
    cli.add_argument("--emit", action="store_true", help="write verified sources under BUILD/tuff-mixin")
    cli.add_argument("--mapped", action="store_true", help=argparse.SUPPRESS)
    cli.add_argument("--jobs", type=int, default=os.getenv("TUFF_MIXIN_JOBS", min(6, os.cpu_count() or 1)))
    cli.add_argument("--no-cache", action="store_true", default=os.getenv("TUFF_MIXIN_CACHE") == "0")
    args = cli.parse_args()
    if args.jobs < 1:
        cli.error("--jobs must be positive")
    report = dict(ok=False, mode="emit" if args.emit else "plan", target=args.target, warnings=[])
    try:
        plan(args, report)
    except (ValueError, OSError, KeyError) as error:
        report["error"] = str(error)
    if args.mapped and report["ok"]:
        print(f"Verified {len(report['sites'])} Mixin sites for {args.target}")
    else:
        print(json.dumps(report, indent=2, ensure_ascii=False, sort_keys=True))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
