"""Run standalone PL-009/010/029 checks in a private Linux build tree."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
MOD = HERE.parents[1]


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def main(root):
    env = os.environ.copy()
    for key in ("CPATH", "CPLUS_INCLUDE_PATH", "C_INCLUDE_PATH", "CMAKE_PREFIX_PATH",
                "TuffPlugin_DIR", "TuffPlugin_ROOT"):
        env.pop(key, None)

    def run(*args, capture=False):
        print("+", shlex.join(map(str, args)), flush=True)
        return subprocess.run(args, cwd=root, env=env, check=True, text=True,
                              stdout=subprocess.PIPE if capture else None).stdout

    def build(source, dest, prefix):
        run("cmake", "-G", "Ninja", "-S", source, "-B", dest, "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_CXX_FLAGS=-Wall -Wextra -Werror", f"-DCMAKE_PREFIX_PATH={prefix}",
            "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF")
        run("cmake", "--build", dest)

    # Move the installed package and remove both SDK source and build trees
    # before configuring any external consumer.
    shutil.copytree(MOD / "sdk", root / "sdk")
    build("sdk", "build-sdk", root / "stage")
    run("cmake", "--install", "build-sdk", "--prefix", root / "stage")
    prefix = root / "relocated"
    (root / "stage").rename(prefix)
    for name in ("sdk", "build-sdk"):
        shutil.rmtree(root / name)
    headers = prefix / "include"
    shutil.copytree(HERE, root / "fixtures")
    flags = ["-O2", "-Wall", "-Wextra", "-Werror", "-I", headers]
    cc, cxx = env.get("CC", "cc"), env.get("CXX", "c++")
    run(cc, "-std=c11", *flags, "fixtures/layout.c", "-o", "layout-c")
    run(cxx, "-std=c++20", *flags, "-x", "c++", "fixtures/layout.c", "-o", "layout-cpp")
    run(cxx, "-std=c++20", *flags, "fixtures/jobs.cpp", "-o", "jobs")
    run("./jobs")
    print("PASS SDK self-cancellation and one-shot capture release")
    c = run("./layout-c", capture=True)
    cpp = run("./layout-cpp", capture=True)
    check(c == cpp, f"Layout mismatch:\n{c}\n{cpp}")
    print("PASS C11/C++20 layout and minimum minor gate\n" + c, flush=True)
    run(cc, "-std=c11", *flags, "fixtures/host.c", "-ldl", "-o", "host")
    build("fixtures", "build-fixtures", prefix)
    for name in ("empty", "hello", "fault", "callbacks"):
        if name in ("empty", "hello"):
            plugin_id = "demo." + name
            shutil.copytree(MOD / "examples" / name, root / name)
            build(name, "build-" + name, prefix)
            package = root / "plugins" / plugin_id
            run("cmake", "--install", "build-" + name, "--prefix", package)
            manifest = tomllib.loads((package / "plugin.toml").read_text(encoding="utf-8"))
            requires = ["player.read@1", "message.send@1", "command@1", "scheduler@1"]
            check(manifest == {
                "plugin": {"id": plugin_id, "version": "1.0.0", "schema": 1, "abi_major": 1,
                           "min_abi_minor": 4, "requires": requires if name == "hello" else []},
                "library": {"linux_x86_64": name + ".so"},
            }, f"Bad {name} manifest")
        else:
            plugin_id = "test." + name
            package = root / "build-fixtures"
        library = package / (name + ".so")
        symbols = run("nm", "-D", "--defined-only", "-P", library, capture=True)
        check([row.split()[0] for row in symbols.splitlines()] == ["tuff_plugin_query_v1"],
              f"Unexpected exports: {symbols}")
        dynamic = run("readelf", "-d", library, capture=True)
        needed = [line for line in dynamic.splitlines() if "(NEEDED)" in line]
        print(*needed, sep="\n", flush=True)
        check("tuff" not in dynamic.lower() and "RUNPATH" not in dynamic and "RPATH" not in dynamic,
              f"Unexpected dependency or search path: {dynamic}")
        run("./host", library, plugin_id)
    print("PASS standalone SDK, examples, exceptions and ELF exports")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="tuff-sdk-", dir="/tmp") as temp:
        main(Path(temp))
