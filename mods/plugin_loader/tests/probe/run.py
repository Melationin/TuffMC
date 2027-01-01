"""PL-006: build and run the standalone Linux probe without the TUFF build tree."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile


def main():
    source = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="pl006-", dir="/tmp") as directory:
        root = Path(directory)
        sdk = root / "sdk"
        sdk.mkdir()
        shutil.copyfile(source / "probe.h", sdk / "probe.h")
        for name in ("host.c", "plugin.cpp"):
            shutil.copyfile(source / name, root / name)

        env = os.environ.copy()
        for key in ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH"):
            env.pop(key, None)

        def run(*args, capture=False):
            print("+", shlex.join(args), flush=True)
            return subprocess.run(args, cwd=root, env=env, check=True, text=True,
                                  stdout=subprocess.PIPE if capture else None).stdout

        cc = env.get("CC", "cc")
        cxx = env.get("CXX", "c++")
        for compiler in (cc, cxx):
            print(run(compiler, "--version", capture=True).splitlines()[0], flush=True)
        flags = ["-Isdk", "-O2", "-Wall", "-Wextra", "-Werror"]
        run(cc, "-std=c11", *flags, "host.c", "-ldl", "-o", "host")
        run(cxx, "-std=c++20", *flags, "-fPIC", "-fvisibility=hidden", "-shared",
            "-Wl,-z,defs", "plugin.cpp", "-o", "plugin.so")
        symbols = run("nm", "-D", "--defined-only", "-P", "plugin.so", capture=True)
        if [line.split()[0] for line in symbols.splitlines()] != ["tuff_plugin_query_v1"]:
            raise SystemExit(f"Unexpected dynamic exports:\n{symbols}")
        print("PASS sole export tuff_plugin_query_v1", flush=True)
        run("./host", "./plugin.so")


if __name__ == "__main__":
    main()
