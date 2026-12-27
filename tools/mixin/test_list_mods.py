"""Exercise the public server CLI without assets, a world, or a build directory."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def check(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def main():
    server = Path(sys.argv[1]).resolve()
    report = json.loads(Path(sys.argv[2]).read_bytes()) if len(sys.argv) == 3 else None
    with tempfile.TemporaryDirectory() as directory:
        folder = Path(directory)
        exe = folder / server.name
        shutil.copy2(server, exe)
        # Copy any DLLs beside the Windows executable, never the Mod reports.
        if sys.platform == "win32":
            for dll in server.parent.glob("*.dll"):
                shutil.copy2(dll, folder / dll.name)
        (folder / "report.json").write_text("deliberately invalid")
        (folder / "mod.toml").write_text('id = "not.compiled"')
        initial = set(folder.iterdir())

        def query(*args, code=0):
            run = subprocess.run([exe, *args], cwd=folder, capture_output=True, timeout=15)
            check(run.returncode == code, (args, run.returncode, run.stderr))
            return run.stdout.decode("utf-8")

        plain = query("--list-mods")
        raw = query("--list-mods", "--json")
        check(query("--json", "--list-mods") == raw, "argument order changed output")
        data = json.loads(raw)
        check(data["schema_version"] == 1, data)
        mods = data["mods"]
        check(f"Compiled Mods: {len(mods)}" in plain, plain)
        check(plain.startswith(query("--version")), "version header changed")
        if report:
            check(report["ok"] and report["mode"] == "emit", "need a successful emission")
            check(data == report["manifest"], "wrong embedded manifest")
            check([m["id"] for m in mods] == report["order"], mods)
            for mod in mods:
                key = mod["id"]
                counts = [v["selected"] for k, v in report["matches"].items() if k.startswith(key + "#")]
                check(mod["version"] == report["versions"][key] and mod["mixin_api"] == 1, mod)
                check(mod["target"] == report["target"] and mod["injections"] == len(counts)
                      and mod["sites"] == sum(counts) and counts, mod)
                check(f"{key}  {mod['version']}  {mod['target']}" in plain, plain)
            digest = data.pop("digest")
            payload = json.dumps(data, sort_keys=True, separators=(",", ":")).encode()
            check(hashlib.sha256(payload).hexdigest() == digest, "digest mismatch")
        else:
            check(data == {"schema_version": 1, "digest": None, "mods": []}, data)
        query("--list-mods", "--check-world", ".", code=2)
        check(set(folder.iterdir()) == initial, "list query created server files")


if __name__ == "__main__":
    main()
