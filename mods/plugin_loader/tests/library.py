"""PL-014/015: run each Linux loader scenario in a fresh process."""

import os
import shutil
from pathlib import Path
import subprocess
import tempfile


def main():
    mod = Path(__file__).resolve().parents[1]
    src = mod / "tests/library"
    flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-I", mod / "sdk/include"]
    cxx = [os.environ.get("CXX", "c++"), "-std=c++20", *flags]
    cc = [os.environ.get("CC", "cc"), "-std=c11", *flags]
    shared = ["-shared", "-fPIC"]

    with tempfile.TemporaryDirectory(prefix="pl014-015-", dir="/tmp") as root:
        def run(*args):
            subprocess.run(args, cwd=root, check=True, timeout=60)

        run(*cxx, "-I", mod, src / "host.cpp", mod / "runtime/library.cpp", mod / "runtime/catalog.cpp",
            "-ldl", "-pthread", "-o", "host")
        for name in ("sdk", "plugin"):
            run(*cxx, *shared, "-fvisibility=hidden", "-Wl,-z,defs",
                src / f"{name}.cpp", "-o", f"{name}.so")
        for name, options in [
            ("missing", []), ("data", ["-DDATA_ENTRY"]), ("now", ["-DUNRESOLVED"]),
            ("dependency", ["-Wl,--no-as-needed", "-L.", "-l:sdk.so", "-Wl,-rpath," + root]),
        ]:
            run(*cc, *shared, src / "conflict.c", *options, "-o", f"{name}.so")

        def case(name, error="", mapped=1, image="plugin"):
            run("./host", name, image + ".so", error, str(mapped))
            print("PASS", name, flush=True)

        package = Path(root) / "plugins/demo"
        binary = package / "bin/linux-x86_64/demo.so"
        binary.parent.mkdir(parents=True)
        shutil.copyfile(Path(root) / "sdk.so", binary)
        (package / "plugin.toml").write_text("""[plugin]
schema = 1
id = "demo"
version = "1.0.0"
abi_major = 1
min_abi_minor = 1
requires = ["player.read@1"]
optional = ["log@2"]
[library]
linux_x86_64 = "bin/linux-x86_64/demo.so"
""", encoding="utf-8")
        case("catalog", image="sdk")
        case("fd-limit")
        case("sdk", image="sdk")
        case("preflight-major", "manifest ABI", 0)
        case("preflight-minor", "manifest ABI", 0)
        case("preflight-required", "log@2", 0)
        case("empty", "empty library", 0)
        case("corrupt", "dlopen", 0)
        case("now", "missing_plugin_symbol", 0, "now")
        case("missing", "tuff_plugin_query_v1", 1, "missing")
        case("data", "expected local function", 1, "data")
        case("dependency", "expected local function", 1, "dependency")
        case("throw", "query threw")
        case("status", "query failed with status 2")
        for name in ("empty-table", "short-header", "short-table", "oversize"):
            case(name, "TpPlugin size")
        for name in ("major", "minor"):
            case(name, "TpPlugin ABI")
        for name in ("id", "null-id", "long-id"):
            case(name, "id mismatch")
        for name in ("version", "null-version"):
            case(name, "version mismatch")
        for name in ("create", "load", "enable", "disable", "destroy"):
            case(name, "missing plugin lifecycle callback")
        case("limit")


if __name__ == "__main__":
    main()
