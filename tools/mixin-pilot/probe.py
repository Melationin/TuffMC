"""Replay one specific Linux/Ninja tuff_core compile command. No engine edits."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("tool", type=Path)
    parser.add_argument("resource_dir", type=Path)
    parser.add_argument("--negative", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    db = json.loads((build / "compile_commands.json").read_text())
    obj = "CMakeFiles/tuff_core.dir/src/world/entity/item/item_entity.cpp.o"
    rows = [r for r in db if r.get("output") == obj]
    require(len(rows) == 1, "expected one Ninja tuff_core item_entity.cpp entry")
    row = rows[0]
    src = Path(row["file"])
    cmd = shlex.split(row["command"])
    pch = build / "CMakeFiles/tuff_core.dir/cmake_pch.hxx"
    require(Path(row["directory"]) == build and src.is_absolute(), "unexpected paths")
    require(cmd[0] in ("/usr/bin/c++", "/usr/bin/g++") and
            cmd[-7:] == ["-Winvalid-pch", "-include", str(pch), "-o", obj, "-c", str(src)],
            "expected the GCC + PCH profile, inspect command before adapting")
    flags = cmd[1:-7]
    for flag in flags:
        require(flag in ("-O3", "-DNDEBUG", "-std=c++20", "-Wall", "-Wextra",
                         "-Wpedantic", "-isystem") or flag.startswith(("-I/", "-D", "/")),
                f"unreviewed flag: {flag}")
    source = src.read_bytes()
    destination = build / "mixin-pilot"
    destination.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination) as temp:
        header = Path(temp) / "analysis.hxx"
        # The supported profile contains only angle includes. Never consume
        # GCC's adjacent .gch or change relative quoted include resolution.
        require(b'"' not in pch.read_bytes(), "inspect quoted PCH includes")
        header.write_bytes(pch.read_bytes())
        command = [str(args.tool.resolve()), str(src), *flags, "-include", str(header),
                   "-resource-dir=" + str(args.resource_dir.resolve())]
        print(shlex.join(command), flush=True)

        def run(text, rejection=None):
            result = subprocess.run(command, cwd=build, input=text, capture_output=True)
            log = result.stderr.decode()
            print(log, end="", flush=True)
            if rejection:
                require(result.returncode == 1 and not result.stdout and
                        f"pilot: {rejection}" in log, f"expected rejection: {rejection}")
            else:
                require(result.returncode == 0 and result.stdout and "pilot: verified" in log,
                        "transformation failed")
            return result.stdout

        generated = run(source)
        if args.negative:
            # Only fixtures use text matching. The tool selects from the AST.
            begin = source.index(b"world.entitySectionManager().visitItemMergeCandidates(")
            end = source.index(b"});", begin) + 3
            site = source[begin:end]
            for fixture, reason in [
                (b"", "no direct call"),
                (site + b"\n" + site, "ambiguous call"),
                (b"[&] { " + site + b" }();", "no direct call"),
                (b"\n#define PILOT_RECEIVER world\n" + site.replace(b"world.", b"PILOT_RECEIVER."),
                 "macro or foreign file"),
            ]:
                run(source[:begin] + fixture + source[end:], reason)
            run(generated, "no direct call")
        require(src.read_bytes() == source, "input changed")
        output = Path(temp) / "item_entity.cpp"
        output.write_bytes(generated)
        output.replace(destination / output.name)
        print("source", hashlib.sha256(source).hexdigest())
        print("output", hashlib.sha256(generated).hexdigest(), destination / output.name)


if __name__ == "__main__":
    main()
