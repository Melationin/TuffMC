#!/usr/bin/env python3
"""Regression tests for tuff_create_test_world directory safety guards."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile


def run_tool(tool: str, args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [tool, *args],
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tool", required=True)
    parsed = parser.parse_args()
    tool = parsed.tool

    with tempfile.TemporaryDirectory(prefix="tuff-create-world-safety-") as tmp:
        root = Path(tmp)

        # 1. Unsafe paths (dot, root, parent traversal) must be refused.
        for bad in [".", "/", "../escape_dir"]:
            res = run_tool(tool, [bad])
            assert res.returncode != 0, f"expected refusal for unsafe path {bad!r}"

        # 2. Non-existent directory succeeds and writes .tuff_test_world marker.
        fresh_dir = root / "fresh_world"
        res = run_tool(tool, [str(fresh_dir)])
        assert res.returncode == 0, res.stderr
        assert (fresh_dir / ".tuff_test_world").is_file(), "marker missing in fresh world"
        assert (fresh_dir / "level.dat").is_file(), "level.dat missing in fresh world"

        # 3. Existing empty directory succeeds and writes marker.
        empty_dir = root / "empty_world"
        empty_dir.mkdir()
        res = run_tool(tool, [str(empty_dir)])
        assert res.returncode == 0, res.stderr
        assert (empty_dir / ".tuff_test_world").is_file(), "marker missing in empty world"
        assert (empty_dir / "level.dat").is_file(), "level.dat missing in empty world"

        # 4. Existing non-empty directory WITHOUT marker must be refused even with --force.
        unmarked_dir = root / "user_data"
        unmarked_dir.mkdir()
        sentinel = unmarked_dir / "important.txt"
        sentinel.write_text("do-not-delete", encoding="utf-8")
        for extra_args in ([], ["--force"], ["--overwrite"]):
            res = run_tool(tool, [str(unmarked_dir), *extra_args])
            assert res.returncode != 0, (
                f"expected refusal on unmarked non-empty dir with {extra_args}"
            )
            assert sentinel.is_file() and sentinel.read_text(encoding="utf-8") == "do-not-delete", (
                f"sentinel damaged when invoked with {extra_args}"
            )
            assert not (unmarked_dir / ".tuff_test_world").exists()

        # 5. Existing marked directory is refused without --force, overwritten with --force / --overwrite.
        extra = fresh_dir / "extra_artifact.txt"
        extra.write_text("stale", encoding="utf-8")
        res = run_tool(tool, [str(fresh_dir)])
        assert res.returncode != 0, "marked directory without --force must be refused"
        assert extra.is_file(), "extra file must not be removed on refusal"

        res = run_tool(tool, [str(fresh_dir), "--force"])
        assert res.returncode == 0, res.stderr
        assert not extra.exists(), "--force must regenerate marked directory cleanly"
        assert (fresh_dir / ".tuff_test_world").is_file()
        assert (fresh_dir / "level.dat").is_file()

        extra2 = fresh_dir / "extra_artifact_2.txt"
        extra2.write_text("stale2", encoding="utf-8")
        res = run_tool(tool, ["--overwrite", str(fresh_dir)])
        assert res.returncode == 0, res.stderr
        assert not extra2.exists(), "--overwrite must regenerate marked directory cleanly"
        assert (fresh_dir / ".tuff_test_world").is_file()

        shutil.rmtree(fresh_dir)

    print("create_test_world_safety passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
