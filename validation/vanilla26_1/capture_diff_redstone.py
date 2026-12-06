#!/usr/bin/env python3
"""Capture real Vanilla Minecraft Java Edition 26.1 golden oracle data for
Redstone, Pistons, Hoppers, Dispensers/Droppers, Copper Bulb, Torch Burnout,
and Block Update Order differential testing against TuffMC.

Launches the official 26.1 dedicated server JAR in a unique temporary directory
under /tmp/vanilla26_1_diff_redstone_* on loopback port 25611 with eula=true,
online-mode=false, level-type=minecraft:flat, enable-rcon=false (stdin/stdout),
runs 17 deterministic scenarios while tick-frozen, writes
validation/vanilla26_1/golden_redstone_26_1.json, and stops the server cleanly.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from typing import Any

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
SERVER_JAR = SCRIPT_DIR / "server.jar"
DEFAULT_OUTPUT = SCRIPT_DIR / "golden_redstone_26_1.json"
EXPECTED_JAR_SHA1 = "3872a7f07a1a595e651aef8b058dfc2bb3772f46"
DEFAULT_JAVA = os.environ.get("JAVA_26", "/home/zhddsj/jdk25/bin/java")
SERVER_PORT = 25611


def parse_snbt_items(raw: str) -> list[dict[str, Any]]:
    """Parse Vanilla 26.1 `data get block x y z Items` output into normalized item dicts."""
    if "Found no elements matching Items" in raw or "has the following block data: []" in raw:
        return []
    m = re.search(r"has the following block data:\s*(\[.*\])\s*$", raw.strip())
    if not m:
        return []
    body = m.group(1).strip()
    if body == "[]":
        return []

    # Split top-level compound entries inside [...] respecting nested braces/quotes.
    inner = body[1:-1].strip()
    entries: list[str] = []
    depth = 0
    in_str = False
    escape = False
    start = 0
    for idx, ch in enumerate(inner):
        if in_str:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_str = False
            continue
        if ch == '"':
            in_str = True
        elif ch == "{":
            if depth == 0:
                start = idx
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                entries.append(inner[start : idx + 1])

    items: list[dict[str, Any]] = []
    for entry in entries:
        slot_m = re.search(r"\bSlot\s*:\s*(\d+)b?\b", entry)
        count_m = re.search(r"\bcount\s*:\s*(\d+)b?\b", entry)
        id_m = re.search(r'\bid\s*:\s*"([^"]+)"', entry)
        if not (slot_m and count_m and id_m):
            raise RuntimeError(f"Failed to parse SNBT item entry: {entry!r} from {raw!r}")
        item_obj: dict[str, Any] = {
            "slot": int(slot_m.group(1)),
            "id": id_m.group(1),
            "count": int(count_m.group(1)),
        }
        dmg_m = re.search(r'"minecraft:damage"\s*:\s*(\d+)', entry)
        if dmg_m:
            item_obj["damage"] = int(dmg_m.group(1))
        items.append(item_obj)
    items.sort(key=lambda it: it["slot"])
    return items


class VanillaServer:
    def __init__(self, java_bin: str, jar_path: pathlib.Path, run_dir: pathlib.Path, port: int):
        self.java_bin = java_bin
        self.jar_path = jar_path
        self.run_dir = run_dir
        self.port = port
        self.proc: subprocess.Popen[str] | None = None
        self.log_fp = None
        self.sync_counter = 0

    def start(self) -> None:
        (self.run_dir / "eula.txt").write_text("eula=true\n", encoding="ascii")
        (self.run_dir / "server.properties").write_text(
            "\n".join(
                [
                    "server-ip=127.0.0.1",
                    f"server-port={self.port}",
                    "online-mode=false",
                    r"level-type=minecraft\:flat",
                    "enable-rcon=false",
                    "enable-command-block=false",
                    "spawn-protection=0",
                    "view-distance=6",
                    "simulation-distance=6",
                    "max-players=1",
                    "level-name=diff-redstone-world",
                    "pause-when-empty-seconds=-1",
                    "sync-chunk-writes=false",
                ]
            )
            + "\n",
            encoding="ascii",
        )
        self.log_fp = (self.run_dir / "server.log").open("w", encoding="utf-8")
        self.proc = subprocess.Popen(
            [
                self.java_bin,
                "-Xms512M",
                "-Xmx2G",
                "-jar",
                str(self.jar_path),
                "nogui",
            ],
            cwd=self.run_dir,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            encoding="utf-8",
            errors="replace",
        )
        deadline = time.monotonic() + 180.0
        while time.monotonic() < deadline:
            line = self._readline()
            if "Done (" in line:
                return
        raise RuntimeError("Timed out waiting for Vanilla 26.1 server startup")

    def _readline(self) -> str:
        assert self.proc is not None and self.proc.stdout is not None
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(f"Server exited unexpectedly with code {self.proc.poll()}")
        if self.log_fp:
            self.log_fp.write(line)
            self.log_fp.flush()
        return line

    def send(self, commands: list[str]) -> None:
        assert self.proc is not None and self.proc.stdin is not None
        for cmd in commands:
            self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.flush()

    def sync(self, commands: list[str]) -> list[str]:
        self.sync_counter += 1
        marker = f"__DIFF_SYNC_{self.sync_counter}_{uuid.uuid4().hex[:6]}"
        self.send(list(commands) + [f"say {marker}"])
        out: list[str] = []
        while True:
            line = self._readline()
            out.append(line)
            if marker in line:
                return out

    def game_time(self) -> int:
        out = self.sync(["time query gametime"])
        for line in reversed(out):
            m = re.search(r"time is (\d+)", line, re.IGNORECASE)
            if m:
                return int(m.group(1))
        raise RuntimeError(f"Failed to query gametime: {out[-5:]}")

    def step(self, ticks: int) -> int:
        if ticks <= 0:
            return self.game_time()
        before = self.game_time()
        target = before + ticks
        self.send([f"tick step {ticks}"])
        deadline = time.monotonic() + 60.0
        while time.monotonic() < deadline:
            now = self.game_time()
            if now == target:
                return now
            if now > target:
                raise RuntimeError(f"gameTime overshot: expected {target}, got {now}")
            time.sleep(0.01)
        raise RuntimeError(f"Timed out waiting for tick step {ticks} (before={before})")

    def query_blocks(self, queries: list[tuple[str, int, int, int, list[str]]]) -> dict[str, str]:
        """Batch-query multiple block positions against finite candidate block states."""
        tag = f"BLK_{self.sync_counter + 1}"
        cmds: list[str] = []
        for key, x, y, z, candidates in queries:
            for idx, cand in enumerate(candidates):
                cmds.append(f"execute if block {x} {y} {z} {cand} run say {tag} {key} {idx}")
        out = self.sync(cmds)
        matches: dict[str, list[str]] = {q[0]: [] for q in queries}
        cand_map = {q[0]: q[4] for q in queries}
        pat = re.compile(rf"{re.escape(tag)} (\S+) (\d+)")
        for line in out:
            m = pat.search(line)
            if m:
                key, idx = m.group(1), int(m.group(2))
                if key in matches:
                    matches[key].append(cand_map[key][idx])
        result: dict[str, str] = {}
        for key, _, x, y, z in [(q[0], q[4], q[1], q[2], q[3]) for q in queries]:
            found = matches[key]
            if len(found) != 1:
                raise RuntimeError(
                    f"Block query mismatch for {key} at ({x},{y},{z}): matched={found}, candidates={cand_map[key]}"
                )
            result[key] = found[0]
        return result

    def query_wire_powers(self, positions: list[tuple[str, int, int, int]]) -> dict[str, int]:
        cands = [f"minecraft:redstone_wire[power={p}]" for p in range(16)]
        raw = self.query_blocks([(k, x, y, z, cands) for k, x, y, z in positions])
        out: dict[str, int] = {}
        for k, val in raw.items():
            m = re.search(r"power=(\d+)", val)
            assert m is not None
            out[k] = int(m.group(1))
        return out

    def query_items(self, x: int, y: int, z: int) -> list[dict[str, Any]]:
        out = self.sync([f"data get block {x} {y} {z} Items"])
        for line in out:
            if "has the following block data:" in line or "Found no elements matching Items" in line:
                return parse_snbt_items(line)
        raise RuntimeError(f"No data response for Items at ({x},{y},{z}): {out}")

    def query_comparator_signal(self, x: int, y: int, z: int) -> int:
        out = self.sync([f"data get block {x} {y} {z} OutputSignal"])
        for line in out:
            m = re.search(r"has the following block data:\s*(\d+)", line)
            if m:
                return int(m.group(1))
        raise RuntimeError(f"No OutputSignal response at ({x},{y},{z}): {out}")

    def query_entity_count(self, x: float, y: float, z: float, radius: float, entity_type: str) -> int:
        out = self.sync(
            [
                f"execute store result storage tuff:diff count int 1 if entity @e[type={entity_type},x={x},y={y},z={z},distance=..{radius}]",
                "data get storage tuff:diff count",
            ]
        )
        for line in reversed(out):
            m = re.search(r"has the following contents:\s*(\d+)", line)
            if m:
                return int(m.group(1))
        raise RuntimeError(f"No entity count response for {entity_type}: {out}")

    def stop(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            try:
                self.send(["stop"])
                self.proc.wait(timeout=60)
            except Exception:
                self.proc.kill()
                self.proc.wait(timeout=10)
        if self.log_fp is not None:
            self.log_fp.close()
            self.log_fp = None


def build_floor(srv: VanillaServer, x1: int, y: int, z1: int, x2: int, z2: int) -> None:
    srv.sync([f"fill {x1} {y} {z1} {x2} {y} {z2} minecraft:smooth_stone"])


def run_all_scenarios(srv: VanillaServer) -> dict[str, Any]:
    scenarios: dict[str, Any] = {}

    # ------------------------------------------------------------------
    # 1. Sticky piston 1-tick block spit & re-grab
    # ------------------------------------------------------------------
    ox, oy, oz = 2, 100, 2
    srv.sync(
        [
            f"setblock {ox} {oy} {oz} minecraft:sticky_piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz} minecraft:stone",
        ]
    )
    # 1-tick pulse #1 -> spit block to ox+2
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:redstone_block"])
    srv.step(1)
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:air"])
    srv.step(5)
    after_spit = srv.query_blocks(
        [
            ("piston", ox, oy, oz, ["minecraft:sticky_piston[extended=false]", "minecraft:sticky_piston[extended=true]"]),
            ("pos1", ox + 1, oy, oz, ["minecraft:air", "minecraft:stone", "minecraft:piston_head"]),
            ("pos2", ox + 2, oy, oz, ["minecraft:air", "minecraft:stone"]),
        ]
    )
    # 1-tick pulse #2 -> re-grab block back to ox+1
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:redstone_block"])
    srv.step(1)
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:air"])
    srv.step(5)
    after_regrab = srv.query_blocks(
        [
            ("piston", ox, oy, oz, ["minecraft:sticky_piston[extended=false]", "minecraft:sticky_piston[extended=true]"]),
            ("pos1", ox + 1, oy, oz, ["minecraft:air", "minecraft:stone", "minecraft:piston_head"]),
            ("pos2", ox + 2, oy, oz, ["minecraft:air", "minecraft:stone"]),
        ]
    )
    scenarios["sticky_piston_1tick_spit_regrab"] = {
        "origin": [ox, oy, oz],
        "after_spit": after_spit,
        "after_regrab": after_regrab,
    }

    # ------------------------------------------------------------------
    # 2. Piston push limit (12 vs 13 blocks)
    # ------------------------------------------------------------------
    ox, oy, oz = 17, 100, 2
    cmds = [f"setblock {ox} {oy} {oz} minecraft:piston[facing=east,extended=false]"]
    for i in range(1, 13):
        cmds.append(f"setblock {ox+i} {oy} {oz} minecraft:stone")
    cmds.append(f"setblock {ox} {oy} {oz+4} minecraft:piston[facing=east,extended=false]")
    for i in range(1, 14):
        cmds.append(f"setblock {ox+i} {oy} {oz+4} minecraft:stone")
    srv.sync(cmds)
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+4} minecraft:redstone_block",
        ]
    )
    srv.step(5)
    push_limit = srv.query_blocks(
        [
            ("p12_base", ox, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("p12_pos1", ox + 1, oy, oz, ["minecraft:piston_head", "minecraft:stone"]),
            ("p12_pos12", ox + 12, oy, oz, ["minecraft:stone", "minecraft:air"]),
            ("p12_pos13", ox + 13, oy, oz, ["minecraft:stone", "minecraft:air"]),
            ("p13_base", ox, oy, oz + 4, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("p13_pos1", ox + 1, oy, oz + 4, ["minecraft:piston_head", "minecraft:stone"]),
            ("p13_pos13", ox + 13, oy, oz + 4, ["minecraft:stone", "minecraft:air"]),
            ("p13_pos14", ox + 14, oy, oz + 4, ["minecraft:stone", "minecraft:air"]),
        ]
    )
    scenarios["piston_push_limit_12_vs_13"] = {
        "origin": [ox, oy, oz],
        "result": push_limit,
    }

    # ------------------------------------------------------------------
    # 3. Immovable blocks (obsidian, extended piston, chest, stone+obsidian)
    # ------------------------------------------------------------------
    ox, oy, oz = 34, 100, 2
    srv.sync(
        [
            # Case A: obsidian
            f"setblock {ox} {oy} {oz} minecraft:piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz} minecraft:obsidian",
            # Case B: extended piston (first extend a north-facing piston at ox+1,oy,oz+3)
            f"setblock {ox} {oy} {oz+3} minecraft:piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz+3} minecraft:piston[facing=north,extended=false]",
            f"setblock {ox+1} {oy} {oz+4} minecraft:redstone_block",
            # Case C: chest (container block entity)
            f"setblock {ox} {oy} {oz+7} minecraft:piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz+7} minecraft:chest[facing=north]",
            # Case D: stone followed by obsidian
            f"setblock {ox} {oy} {oz+10} minecraft:piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz+10} minecraft:stone",
            f"setblock {ox+2} {oy} {oz+10} minecraft:obsidian",
        ]
    )
    srv.step(4)  # let Case B's north piston extend
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+3} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+7} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+10} minecraft:redstone_block",
        ]
    )
    srv.step(5)
    immovable = srv.query_blocks(
        [
            ("obsidian_piston", ox, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("obsidian_block", ox + 1, oy, oz, ["minecraft:obsidian", "minecraft:piston_head"]),
            ("ext_piston_pusher", ox, oy, oz + 3, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("ext_piston_target", ox + 1, oy, oz + 3, ["minecraft:piston[extended=true]", "minecraft:piston[extended=false]", "minecraft:piston_head"]),
            ("chest_piston", ox, oy, oz + 7, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("chest_block", ox + 1, oy, oz + 7, ["minecraft:chest", "minecraft:piston_head"]),
            ("stone_obs_piston", ox, oy, oz + 10, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("stone_obs_stone", ox + 1, oy, oz + 10, ["minecraft:stone", "minecraft:piston_head"]),
        ]
    )
    scenarios["piston_immovable_blocks"] = {
        "origin": [ox, oy, oz],
        "result": immovable,
    }

    # ------------------------------------------------------------------
    # 4. Slime & Honey block chains (slime does not stick to honey)
    # ------------------------------------------------------------------
    ox, oy, oz = 50, 100, 2
    srv.sync(
        [
            # Slime L-shape with gold_block on top, adjacent to honey+iron column at z+1
            f"setblock {ox} {oy} {oz} minecraft:sticky_piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz} minecraft:slime_block",
            f"setblock {ox+1} {oy+1} {oz} minecraft:slime_block",
            f"setblock {ox+1} {oy+2} {oz} minecraft:gold_block",
            f"setblock {ox+1} {oy} {oz+1} minecraft:honey_block",
            f"setblock {ox+1} {oy+1} {oz+1} minecraft:iron_block",
            # Separate honey chain pulling emerald_block at oz+5
            f"setblock {ox} {oy} {oz+5} minecraft:sticky_piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz+5} minecraft:honey_block",
            f"setblock {ox+1} {oy+1} {oz+5} minecraft:emerald_block",
        ]
    )
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+5} minecraft:redstone_block",
        ]
    )
    srv.step(5)
    slime_honey_ext = srv.query_blocks(
        [
            ("slime0_x2", ox + 2, oy, oz, ["minecraft:slime_block", "minecraft:air"]),
            ("slime1_x2", ox + 2, oy + 1, oz, ["minecraft:slime_block", "minecraft:air"]),
            ("gold_x2", ox + 2, oy + 2, oz, ["minecraft:gold_block", "minecraft:air"]),
            ("adj_honey_x1", ox + 1, oy, oz + 1, ["minecraft:honey_block", "minecraft:air"]),
            ("adj_honey_x2", ox + 2, oy, oz + 1, ["minecraft:honey_block", "minecraft:air"]),
            ("adj_iron_x1", ox + 1, oy + 1, oz + 1, ["minecraft:iron_block", "minecraft:air"]),
            ("adj_iron_x2", ox + 2, oy + 1, oz + 1, ["minecraft:iron_block", "minecraft:air"]),
            ("honey_chain_x2", ox + 2, oy, oz + 5, ["minecraft:honey_block", "minecraft:air"]),
            ("emerald_x2", ox + 2, oy + 1, oz + 5, ["minecraft:emerald_block", "minecraft:air"]),
        ]
    )
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:air",
            f"setblock {ox-1} {oy} {oz+5} minecraft:air",
        ]
    )
    srv.step(5)
    slime_honey_ret = srv.query_blocks(
        [
            ("slime0_x1", ox + 1, oy, oz, ["minecraft:slime_block", "minecraft:air"]),
            ("slime1_x1", ox + 1, oy + 1, oz, ["minecraft:slime_block", "minecraft:air"]),
            ("gold_x1", ox + 1, oy + 2, oz, ["minecraft:gold_block", "minecraft:air"]),
            ("gold_x2", ox + 2, oy + 2, oz, ["minecraft:gold_block", "minecraft:air"]),
            ("adj_honey_x1", ox + 1, oy, oz + 1, ["minecraft:honey_block", "minecraft:air"]),
            ("honey_chain_x1", ox + 1, oy, oz + 5, ["minecraft:honey_block", "minecraft:air"]),
            ("emerald_x1", ox + 1, oy + 1, oz + 5, ["minecraft:emerald_block", "minecraft:air"]),
            ("emerald_x2", ox + 2, oy + 1, oz + 5, ["minecraft:emerald_block", "minecraft:air"]),
        ]
    )
    scenarios["slime_honey_block_chains"] = {
        "origin": [ox, oy, oz],
        "extended": slime_honey_ext,
        "retracted": slime_honey_ret,
    }

    # ------------------------------------------------------------------
    # 5. Quasi-connectivity (QC) on Piston + BUD update trigger
    # ------------------------------------------------------------------
    ox, oy, oz = 2, 100, 18
    srv.sync(
        [
            f"setblock {ox} {oy} {oz} minecraft:piston[facing=east,extended=false]",
            f"setblock {ox+1} {oy} {oz} minecraft:stone",
            f"setblock {ox} {oy+2} {oz} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    qc_before_bud = srv.query_blocks(
        [
            ("piston", ox, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("stone_x1", ox + 1, oy, oz, ["minecraft:stone", "minecraft:piston_head"]),
        ]
    )
    srv.sync([f"setblock {ox} {oy} {oz+1} minecraft:stone"])
    srv.step(4)
    qc_after_bud_ext = srv.query_blocks(
        [
            ("piston", ox, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pos1", ox + 1, oy, oz, ["minecraft:stone", "minecraft:piston_head"]),
            ("pos2", ox + 2, oy, oz, ["minecraft:stone", "minecraft:air"]),
        ]
    )
    srv.sync([f"setblock {ox} {oy+2} {oz} minecraft:air"])
    srv.step(4)
    qc_before_ret_bud = srv.query_blocks(
        [("piston", ox, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"])]
    )
    srv.sync([f"setblock {ox} {oy} {oz+1} minecraft:air"])
    srv.step(4)
    qc_after_ret_bud = srv.query_blocks(
        [
            ("piston", ox, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pos1", ox + 1, oy, oz, ["minecraft:air", "minecraft:piston_head"]),
        ]
    )
    scenarios["quasi_connectivity_piston_bud"] = {
        "origin": [ox, oy, oz],
        "before_bud": qc_before_bud,
        "after_bud_extend": qc_after_bud_ext,
        "before_retract_bud": qc_before_ret_bud,
        "after_retract_bud": qc_after_ret_bud,
    }

    # ------------------------------------------------------------------
    # 6. Quasi-connectivity (QC) on Dropper & Dispenser + BUD + 4gt delay
    # ------------------------------------------------------------------
    ox, oy, oz = 18, 100, 18
    build_floor(srv, ox - 1, oy - 1, oz - 1, ox + 5, oz + 7)
    srv.sync(
        [
            # Dropper facing east into chest
            f"setblock {ox} {oy} {oz} minecraft:dropper[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:stone\",count:2}}]}}",
            f"setblock {ox+1} {oy} {oz} minecraft:chest[facing=north]",
            # Dispenser facing east into 1x1 stone basin with water_bucket
            f"setblock {ox} {oy} {oz+4} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:water_bucket\",count:1}}]}}",
            f"setblock {ox+2} {oy} {oz+4} minecraft:smooth_stone",
            f"setblock {ox+1} {oy} {oz+3} minecraft:smooth_stone",
            f"setblock {ox+1} {oy} {oz+5} minecraft:smooth_stone",
            # QC power 2 blocks above each
            f"setblock {ox} {oy+2} {oz} minecraft:redstone_block",
            f"setblock {ox} {oy+2} {oz+4} minecraft:redstone_block",
        ]
    )
    srv.step(6)
    qc_dd_before = {
        "blocks": srv.query_blocks(
            [
                ("dropper", ox, oy, oz, ["minecraft:dropper[triggered=false]", "minecraft:dropper[triggered=true]"]),
                ("dispenser", ox, oy, oz + 4, ["minecraft:dispenser[triggered=false]", "minecraft:dispenser[triggered=true]"]),
                ("basin", ox + 1, oy, oz + 4, ["minecraft:air", "minecraft:water[level=0]"]),
            ]
        ),
        "chest_items": srv.query_items(ox + 1, oy, oz),
    }
    # BUD updates on both
    srv.sync(
        [
            f"setblock {ox} {oy} {oz+1} minecraft:stone",
            f"setblock {ox} {oy} {oz+5} minecraft:stone",
        ]
    )
    srv.step(3)
    qc_dd_t3 = {
        "blocks": srv.query_blocks(
            [
                ("dropper", ox, oy, oz, ["minecraft:dropper[triggered=false]", "minecraft:dropper[triggered=true]"]),
                ("dispenser", ox, oy, oz + 4, ["minecraft:dispenser[triggered=false]", "minecraft:dispenser[triggered=true]"]),
                ("basin", ox + 1, oy, oz + 4, ["minecraft:air", "minecraft:water[level=0]"]),
            ]
        ),
        "chest_items": srv.query_items(ox + 1, oy, oz),
    }
    srv.step(1)  # tick 4 -> fires!
    qc_dd_t4 = {
        "blocks": srv.query_blocks(
            [
                ("dropper", ox, oy, oz, ["minecraft:dropper[triggered=false]", "minecraft:dropper[triggered=true]"]),
                ("dispenser", ox, oy, oz + 4, ["minecraft:dispenser[triggered=false]", "minecraft:dispenser[triggered=true]"]),
                ("basin", ox + 1, oy, oz + 4, ["minecraft:air", "minecraft:water[level=0]"]),
            ]
        ),
        "chest_items": srv.query_items(ox + 1, oy, oz),
        "dropper_items": srv.query_items(ox, oy, oz),
        "dispenser_items": srv.query_items(ox, oy, oz + 4),
    }
    scenarios["quasi_connectivity_dropper_dispenser_bud"] = {
        "origin": [ox, oy, oz],
        "before_bud": qc_dd_before,
        "after_bud_t3": qc_dd_t3,
        "after_bud_t4": qc_dd_t4,
    }

    # ------------------------------------------------------------------
    # 7. Observer 4-chain propagation + 2 facing observers
    # ------------------------------------------------------------------
    ox, oy, oz = 34, 100, 18
    # Observer facing=west observes east? Wait: in Minecraft, observer's `facing` points TOWARD the observed face!
    # So facing=west observes ox-1 and outputs power to ox+1!
    srv.sync(
        [
            f"setblock {ox} {oy} {oz} minecraft:observer[facing=west,powered=false]",
            f"setblock {ox+1} {oy} {oz} minecraft:observer[facing=west,powered=false]",
            f"setblock {ox+2} {oy} {oz} minecraft:observer[facing=west,powered=false]",
            f"setblock {ox+3} {oy} {oz} minecraft:observer[facing=west,powered=false]",
        ]
    )
    srv.step(16)  # settle placement pulses across all 4 observers
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:stone"])
    obs_chain_ticks = []
    for t in range(1, 15):
        srv.step(1)
        st = srv.query_blocks(
            [
                (f"o{i}", ox + i, oy, oz, ["minecraft:observer[powered=false]", "minecraft:observer[powered=true]"])
                for i in range(4)
            ]
        )
        obs_chain_ticks.append({"t": t, "powered": [1 if "true" in st[f"o{i}"] else 0 for i in range(4)]})

    # Sub-case B: Two facing observers (just like observer_validation.py)
    srv.sync(
        [
            f"setblock {ox} {oy} {oz+4} minecraft:observer[facing=east,powered=false]",
            f"setblock {ox+1} {oy} {oz+4} minecraft:observer[facing=west,powered=false]",
        ]
    )
    facing_obs_ticks = []
    for t in range(1, 11):
        srv.step(1)
        st = srv.query_blocks(
            [
                ("a", ox, oy, oz + 4, ["minecraft:observer[powered=false]", "minecraft:observer[powered=true]"]),
                ("b", ox + 1, oy, oz + 4, ["minecraft:observer[powered=false]", "minecraft:observer[powered=true]"]),
            ]
        )
        facing_obs_ticks.append(
            {"t": t, "a": 1 if "true" in st["a"] else 0, "b": 1 if "true" in st["b"] else 0}
        )
    scenarios["observer_chain_and_facing"] = {
        "origin": [ox, oy, oz],
        "chain_4": obs_chain_ticks,
        "facing_pair": facing_obs_ticks,
    }

    # ------------------------------------------------------------------
    # 8. Redstone dust decay (15..0) + diagonal step-up cut (stone vs glass)
    # ------------------------------------------------------------------
    ox, oy, oz = 50, 100, 18
    build_floor(srv, ox - 2, oy - 1, oz - 1, ox + 17, oz + 6)
    wire_cmds = [
        f"setblock {ox+i} {oy} {oz} minecraft:redstone_wire[east=side,west=side,north=none,south=none]"
        for i in range(16)
    ]
    srv.sync(wire_cmds)
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:redstone_block"])
    dust_line = srv.query_wire_powers([(f"w{i}", ox + i, oy, oz) for i in range(16)])
    dust_decay = [dust_line[f"w{i}"] for i in range(16)]

    # Diagonal step-up at oz+4: redstone_block(ox-1) -> wire(ox,oy) -> steps up onto stone(ox+1,oy) wire(ox+1,oy+1)
    srv.sync(
        [
            f"setblock {ox+1} {oy} {oz+4} minecraft:stone",
            f"setblock {ox} {oy} {oz+4} minecraft:redstone_wire[east=up,west=side,north=none,south=none]",
            f"setblock {ox+1} {oy+1} {oz+4} minecraft:redstone_wire[east=side,west=side,north=none,south=none]",
            f"setblock {ox-1} {oy} {oz+4} minecraft:redstone_block",
        ]
    )
    diag_open = srv.query_wire_powers([("upper", ox + 1, oy + 1, oz + 4)])["upper"]
    srv.sync([f"setblock {ox} {oy+1} {oz+4} minecraft:stone"])
    diag_cut_stone = srv.query_wire_powers([("upper", ox + 1, oy + 1, oz + 4)])["upper"]
    srv.sync([f"setblock {ox} {oy+1} {oz+4} minecraft:glass"])
    diag_glass = srv.query_wire_powers([("upper", ox + 1, oy + 1, oz + 4)])["upper"]
    scenarios["dust_and_diagonal_cut"] = {
        "origin": [ox, oy, oz],
        "decay_16": dust_decay,
        "diagonal_open": diag_open,
        "diagonal_cut_stone": diag_cut_stone,
        "diagonal_glass": diag_glass,
    }

    # ------------------------------------------------------------------
    # 9. Repeater delay-3 pulse stretching & side-input locking
    # ------------------------------------------------------------------
    ox, oy, oz = 2, 100, 34
    build_floor(srv, ox - 2, oy - 1, oz - 3, ox + 8, oz + 5)
    # Repeater facing=west outputs east; delay=3 (6 ticks)
    srv.sync([f"setblock {ox+1} {oy} {oz} minecraft:repeater[facing=west,delay=3,locked=false,powered=false]"])
    # 2-tick input pulse
    srv.sync([f"setblock {ox} {oy} {oz} minecraft:redstone_block"])
    rep_pulse_ticks = []
    for t in range(1, 16):
        srv.step(1)
        if t == 2:
            srv.sync([f"setblock {ox} {oy} {oz} minecraft:air"])
        st = srv.query_blocks(
            [("rep", ox + 1, oy, oz, ["minecraft:repeater[powered=false]", "minecraft:repeater[powered=true]"])]
        )
        rep_pulse_ticks.append({"t": t, "powered": 1 if "true" in st["rep"] else 0})

    # Locking: place side repeater FIRST, THEN place redstone_block at oz-2 so neighborChanged powers it
    srv.sync(
        [
            f"setblock {ox+1} {oy} {oz-1} minecraft:repeater[facing=north,delay=1,locked=false,powered=false]",
            f"setblock {ox+1} {oy} {oz-2} minecraft:redstone_block",
        ]
    )
    srv.step(3)
    # Now target is locked=true, powered=false. Power rear input and wait 10 ticks -> must remain powered=false.
    srv.sync([f"setblock {ox} {oy} {oz} minecraft:redstone_block"])
    srv.step(10)
    lock_off_state = srv.query_blocks(
        [
            (
                "rep",
                ox + 1,
                oy,
                oz,
                [
                    "minecraft:repeater[locked=false,powered=false]",
                    "minecraft:repeater[locked=false,powered=true]",
                    "minecraft:repeater[locked=true,powered=false]",
                    "minecraft:repeater[locked=true,powered=true]",
                ],
            )
        ]
    )["rep"]
    # Unlock side repeater -> target updates to powered=true after delay
    srv.sync([f"setblock {ox+1} {oy} {oz-2} minecraft:air"])
    srv.step(10)
    unlocked_on_state = srv.query_blocks(
        [
            (
                "rep",
                ox + 1,
                oy,
                oz,
                [
                    "minecraft:repeater[locked=false,powered=false]",
                    "minecraft:repeater[locked=false,powered=true]",
                    "minecraft:repeater[locked=true,powered=false]",
                    "minecraft:repeater[locked=true,powered=true]",
                ],
            )
        ]
    )["rep"]
    # Re-lock while powered=true, then remove rear input -> must stay locked=true, powered=true!
    srv.sync([f"setblock {ox+1} {oy} {oz-2} minecraft:redstone_block"])
    srv.step(3)
    srv.sync([f"setblock {ox} {oy} {oz} minecraft:air"])
    srv.step(10)
    lock_on_hold_state = srv.query_blocks(
        [
            (
                "rep",
                ox + 1,
                oy,
                oz,
                [
                    "minecraft:repeater[locked=false,powered=false]",
                    "minecraft:repeater[locked=false,powered=true]",
                    "minecraft:repeater[locked=true,powered=false]",
                    "minecraft:repeater[locked=true,powered=true]",
                ],
            )
        ]
    )["rep"]
    # Verify side redstone wire does NOT lock a repeater
    srv.sync(
        [
            f"setblock {ox+1} {oy} {oz-2} minecraft:air",
            f"setblock {ox+1} {oy} {oz+1} minecraft:redstone_wire[north=side,south=side,east=none,west=none]",
            f"setblock {ox+1} {oy} {oz+2} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    side_wire_lock = srv.query_blocks(
        [("rep", ox + 1, oy, oz, ["minecraft:repeater[locked=false]", "minecraft:repeater[locked=true]"])]
    )["rep"]
    scenarios["repeater_timing_and_lock"] = {
        "origin": [ox, oy, oz],
        "pulse_delay3_ticks": rep_pulse_ticks,
        "lock_while_off": lock_off_state,
        "unlocked_turns_on": unlocked_on_state,
        "lock_while_on_holds": lock_on_hold_state,
        "side_wire_does_not_lock": side_wire_lock,
    }

    # ------------------------------------------------------------------
    # 10. Comparator: container fullness, compare vs subtract mode, 2gt delay
    # ------------------------------------------------------------------
    ox, oy, oz = 18, 100, 34
    build_floor(srv, ox - 2, oy - 1, oz - 2, ox + 12, oz + 8)
    srv.sync(
        [
            f"setblock {ox} {oy} {oz} minecraft:chest[facing=north]",
            f"setblock {ox+1} {oy} {oz} minecraft:comparator[facing=west,mode=compare,powered=false]",
            f"setblock {ox+2} {oy} {oz} minecraft:redstone_wire[east=side,west=side,north=none,south=none]",
        ]
    )
    srv.step(3)
    fullness_cases: dict[str, int] = {}

    def set_chest_and_measure(label: str, items_snbt: str) -> None:
        srv.sync([f"data merge block {ox} {oy} {oz} {{Items:[{items_snbt}]}}"])
        # Force comparator update cleanly (data merge marks block entity changed? Let's verify, or step 4 ticks!)
        srv.step(4)
        fullness_cases[label] = srv.query_comparator_signal(ox + 1, oy, oz)

    set_chest_and_measure("empty_0", "")
    set_chest_and_measure("stone_1", '{Slot:0b,id:"minecraft:stone",count:1}')
    set_chest_and_measure(
        "stone_124",
        '{Slot:0b,id:"minecraft:stone",count:64},{Slot:1b,id:"minecraft:stone",count:60}',
    )
    half_slots = ",".join(
        [f'{{Slot:{s}b,id:"minecraft:stone",count:64}}' for s in range(13)]
        + ['{Slot:13b,id:"minecraft:stone",count:32}']
    )
    set_chest_and_measure("stone_half_864", half_slots)
    full_slots = ",".join(f'{{Slot:{s}b,id:"minecraft:stone",count:64}}' for s in range(27))
    set_chest_and_measure("stone_full_1728", full_slots)
    set_chest_and_measure("shovel_1", '{Slot:0b,id:"minecraft:wooden_shovel",count:1}')
    set_chest_and_measure(
        "shovel_2",
        '{Slot:0b,id:"minecraft:wooden_shovel",count:1},{Slot:1b,id:"minecraft:wooden_shovel",count:1}',
    )

    # Compare vs Subtract mode at oz+4:
    # Rear wire strength 10: redstone_block at ox-6 -> 6 wires ox-5..ox -> wire at ox has power 10!
    # Wait: ox=18, so ox-6=12 is inside force-loaded area!
    build_floor(srv, ox - 7, oy - 1, oz + 3, ox + 10, oz + 12)
    rear_cmds = [
        f"setblock {ox-6+i} {oy} {oz+4} minecraft:redstone_wire[east=side,west=side,north=none,south=none]"
        for i in range(1, 7)
    ]
    rear_cmds.append(f"setblock {ox-6} {oy} {oz+4} minecraft:redstone_block")
    rear_cmds.append(f"setblock {ox+1} {oy} {oz+4} minecraft:comparator[facing=west,mode=compare,powered=false]")
    rear_cmds.append(f"setblock {ox+2} {oy} {oz+4} minecraft:redstone_wire[east=side,west=side,north=none,south=none]")
    srv.sync(rear_cmds)
    # Record 2gt delay tick-by-tick on comparator turning on
    comp_delay_ticks = []
    for t in range(1, 5):
        srv.step(1)
        pw = srv.query_wire_powers([("out", ox + 2, oy, oz + 4)])["out"]
        comp_delay_ticks.append({"t": t, "out_power": pw})

    # Side input strength 6 at (ox+1, oy, oz+5): place 10 wires? Easier: lectern/composter/cauldron or wire line!
    # Wire line south-to-north: redstone_block at oz+15 -> no, oz+4 + 10 = oz+14 (z=48, still in 0..63!).
    # Wait: wire at oz+14 (power 15), oz+13 (14), ..., oz+5 (6)! Distance = 9 wires after power 15 -> 10 wires total:
    # z = oz+14..oz+5 => 10 blocks: oz+14=15, oz+13=14, oz+12=13, oz+11=12, oz+10=11, oz+9=10, oz+8=9, oz+7=8, oz+6=7, oz+5=6!
    build_floor(srv, ox, oy - 1, oz + 5, ox + 2, oz + 16)
    side_cmds = [
        f"setblock {ox+1} {oy} {oz+5+i} minecraft:redstone_wire[north=side,south=side,east=none,west=none]"
        for i in range(10)
    ]
    side_cmds.append(f"setblock {ox+1} {oy} {oz+15} minecraft:redstone_block")
    srv.sync(side_cmds)
    srv.step(4)
    rear_pw = srv.query_wire_powers([("rear", ox, oy, oz + 4), ("side", ox + 1, oy, oz + 5), ("out", ox + 2, oy, oz + 4)])
    compare_10_vs_6 = {
        "rear": rear_pw["rear"],
        "side": rear_pw["side"],
        "out": rear_pw["out"],
        "signal": srv.query_comparator_signal(ox + 1, oy, oz + 4),
    }
    # Switch comparator to subtract mode by replacing cleanly and triggering a rear update
    srv.sync(
        [
            f"setblock {ox+1} {oy} {oz+4} minecraft:air",
            f"setblock {ox-6} {oy} {oz+4} minecraft:air",
            f"setblock {ox+1} {oy} {oz+4} minecraft:comparator[facing=west,mode=subtract,powered=false]",
            f"setblock {ox-6} {oy} {oz+4} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    sub_10_vs_6 = {
        "out": srv.query_wire_powers([("out", ox + 2, oy, oz + 4)])["out"],
        "signal": srv.query_comparator_signal(ox + 1, oy, oz + 4),
    }
    # Raise side signal to 12 by placing redstone_block at oz+9 (z+8=15, z+7=14, z+6=13, z+5=12)
    srv.sync([f"setblock {ox+1} {oy} {oz+9} minecraft:redstone_block"])
    srv.step(4)
    sub_10_vs_12 = {
        "side": srv.query_wire_powers([("side", ox + 1, oy, oz + 5)])["side"],
        "out": srv.query_wire_powers([("out", ox + 2, oy, oz + 4)])["out"],
        "signal": srv.query_comparator_signal(ox + 1, oy, oz + 4),
    }
    srv.sync(
        [
            f"setblock {ox+1} {oy} {oz+4} minecraft:air",
            f"setblock {ox-6} {oy} {oz+4} minecraft:air",
            f"setblock {ox+1} {oy} {oz+4} minecraft:comparator[facing=west,mode=compare,powered=false]",
            f"setblock {ox-6} {oy} {oz+4} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    cmp_10_vs_12 = {
        "out": srv.query_wire_powers([("out", ox + 2, oy, oz + 4)])["out"],
        "signal": srv.query_comparator_signal(ox + 1, oy, oz + 4),
    }
    scenarios["comparator_modes_and_fullness"] = {
        "origin": [ox, oy, oz],
        "container_fullness": fullness_cases,
        "delay_ticks": comp_delay_ticks,
        "compare_10_vs_6": compare_10_vs_6,
        "subtract_10_vs_6": sub_10_vs_6,
        "subtract_10_vs_12": sub_10_vs_12,
        "compare_10_vs_12": cmp_10_vs_12,
    }

    # ------------------------------------------------------------------
    # 11. Hopper push vs pull priority & 8-tick cooldown
    # ------------------------------------------------------------------
    ox, oy, oz = 34, 100, 34
    srv.sync(
        [
            f"setblock {ox} {oy+1} {oz} minecraft:chest[facing=north]{{Items:[{{Slot:0b,id:\"minecraft:diamond\",count:5}}]}}",
            f"setblock {ox+1} {oy} {oz} minecraft:chest[facing=north]",
            f"setblock {ox} {oy} {oz} minecraft:hopper[facing=east,enabled=true]{{Items:[{{Slot:0b,id:\"minecraft:emerald\",count:1}}],TransferCooldown:0}}",
        ]
    )
    hopper_timeline = []
    sample_ticks = {1, 2, 3, 8, 9, 10, 16, 17, 25}
    for t in range(1, 26):
        srv.step(1)
        if t in sample_ticks:
            hopper_timeline.append(
                {
                    "t": t,
                    "top": srv.query_items(ox, oy + 1, oz),
                    "hopper": srv.query_items(ox, oy, oz),
                    "east": srv.query_items(ox + 1, oy, oz),
                }
            )
    scenarios["hopper_push_pull_cooldown"] = {
        "origin": [ox, oy, oz],
        "timeline": hopper_timeline,
    }

    # ------------------------------------------------------------------
    # 12. Locked hopper & Vertical double-hopper
    # ------------------------------------------------------------------
    ox, oy, oz = 50, 100, 34
    # Sub-case A: Locked hopper
    srv.sync(
        [
            f"setblock {ox} {oy} {oz+1} minecraft:redstone_block",
            f"setblock {ox} {oy+1} {oz} minecraft:chest[facing=north]{{Items:[{{Slot:0b,id:\"minecraft:gold_ingot\",count:4}}]}}",
            f"setblock {ox+1} {oy} {oz} minecraft:chest[facing=north]",
            f"setblock {ox} {oy} {oz} minecraft:hopper[facing=east,enabled=false]",
        ]
    )
    srv.step(20)
    locked_after_20 = {
        "hopper_state": srv.query_blocks(
            [("h", ox, oy, oz, ["minecraft:hopper[enabled=false]", "minecraft:hopper[enabled=true]"])]
        )["h"],
        "top": srv.query_items(ox, oy + 1, oz),
        "east": srv.query_items(ox + 1, oy, oz),
    }
    srv.sync([f"setblock {ox} {oy} {oz+1} minecraft:air"])
    srv.step(40)
    unlocked_after_40 = {
        "hopper_state": srv.query_blocks(
            [("h", ox, oy, oz, ["minecraft:hopper[enabled=false]", "minecraft:hopper[enabled=true]"])]
        )["h"],
        "top": srv.query_items(ox, oy + 1, oz),
        "hopper": srv.query_items(ox, oy, oz),
        "east": srv.query_items(ox + 1, oy, oz),
    }

    # Sub-case B: Vertical double-hopper at oz+6
    # Place top hopper FIRST (facing east -> side chest), then lower hopper (facing down -> bottom chest),
    # then top chest with 4 iron_ingot!
    srv.sync(
        [
            f"setblock {ox+1} {oy+1} {oz+6} minecraft:chest[facing=north]",
            f"setblock {ox} {oy-1} {oz+6} minecraft:chest[facing=north]",
            f"setblock {ox} {oy+1} {oz+6} minecraft:hopper[facing=east,enabled=true]{{TransferCooldown:0}}",
            f"setblock {ox} {oy} {oz+6} minecraft:hopper[facing=down,enabled=true]{{TransferCooldown:0}}",
            f"setblock {ox} {oy+2} {oz+6} minecraft:chest[facing=north]{{Items:[{{Slot:0b,id:\"minecraft:iron_ingot\",count:4}}]}}",
        ]
    )
    srv.step(50)
    vertical_double = {
        "top_chest": srv.query_items(ox, oy + 2, oz + 6),
        "upper_hopper": srv.query_items(ox, oy + 1, oz + 6),
        "lower_hopper": srv.query_items(ox, oy, oz + 6),
        "side_chest": srv.query_items(ox + 1, oy + 1, oz + 6),
        "bottom_chest": srv.query_items(ox, oy - 1, oz + 6),
    }
    scenarios["hopper_locked_and_vertical_double"] = {
        "origin": [ox, oy, oz],
        "locked_after_20": locked_after_20,
        "unlocked_after_40": unlocked_after_40,
        "vertical_double_after_50": vertical_double,
    }

    # ------------------------------------------------------------------
    # 13. Dispenser: water & lava bucket place and pickup
    # ------------------------------------------------------------------
    ox, oy, oz = 2, 100, 50
    build_floor(srv, ox - 1, oy - 1, oz - 2, ox + 4, oz + 7)
    srv.sync(
        [
            # Water basin at ox+1, oy, oz
            f"setblock {ox+2} {oy} {oz} minecraft:smooth_stone",
            f"setblock {ox+1} {oy} {oz-1} minecraft:smooth_stone",
            f"setblock {ox+1} {oy} {oz+1} minecraft:smooth_stone",
            f"setblock {ox} {oy} {oz} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:water_bucket\",count:1}}]}}",
            # Lava basin at ox+1, oy, oz+4
            f"setblock {ox+2} {oy} {oz+4} minecraft:smooth_stone",
            f"setblock {ox+1} {oy} {oz+3} minecraft:smooth_stone",
            f"setblock {ox+1} {oy} {oz+5} minecraft:smooth_stone",
            f"setblock {ox} {oy} {oz+4} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:lava_bucket\",count:1}}]}}",
        ]
    )
    # Place water & lava
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+4} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    after_place = {
        "blocks": srv.query_blocks(
            [
                ("water_basin", ox + 1, oy, oz, ["minecraft:air", "minecraft:water[level=0]"]),
                ("lava_basin", ox + 1, oy, oz + 4, ["minecraft:air", "minecraft:lava[level=0]"]),
            ]
        ),
        "water_disp": srv.query_items(ox, oy, oz),
        "lava_disp": srv.query_items(ox, oy, oz + 4),
    }
    # Reset & pick up water & lava
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:air",
            f"setblock {ox-1} {oy} {oz+4} minecraft:air",
        ]
    )
    srv.step(1)
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+4} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    after_pickup = {
        "blocks": srv.query_blocks(
            [
                ("water_basin", ox + 1, oy, oz, ["minecraft:air", "minecraft:water[level=0]"]),
                ("lava_basin", ox + 1, oy, oz + 4, ["minecraft:air", "minecraft:lava[level=0]"]),
            ]
        ),
        "water_disp": srv.query_items(ox, oy, oz),
        "lava_disp": srv.query_items(ox, oy, oz + 4),
    }
    scenarios["dispenser_buckets_water_lava"] = {
        "origin": [ox, oy, oz],
        "after_place": after_place,
        "after_pickup": after_pickup,
    }

    # ------------------------------------------------------------------
    # 14. Dispenser: flint & steel (fire + ignite TNT), TNT item, bone meal
    # ------------------------------------------------------------------
    ox, oy, oz = 18, 100, 50
    build_floor(srv, ox - 2, oy - 1, oz - 1, ox + 5, oz + 12)
    srv.sync(
        [
            # A: Flint & steel -> fire on smooth_stone
            f"setblock {ox} {oy} {oz} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:flint_and_steel\",count:1}}]}}",
            # B: Flint & steel -> ignite TNT block at ox+1,oy,oz+3
            f"setblock {ox} {oy} {oz+3} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:flint_and_steel\",count:1}}]}}",
            f"setblock {ox+1} {oy} {oz+3} minecraft:tnt",
            # C: TNT item -> spawn primed TNT at ox+1,oy,oz+6
            f"setblock {ox} {oy} {oz+6} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:tnt\",count:1}}]}}",
            # D: Bone meal -> wheat[age=5] on farmland[moisture=7] at ox+1,oy,oz+9
            f"setblock {ox+1} {oy-1} {oz+9} minecraft:farmland[moisture=7]",
            f"setblock {ox+1} {oy} {oz+9} minecraft:wheat[age=5]",
            f"setblock {ox} {oy} {oz+9} minecraft:dispenser[facing=east,triggered=false]{{Items:[{{Slot:0b,id:\"minecraft:bone_meal\",count:3}}]}}",
        ]
    )
    srv.sync(
        [
            f"setblock {ox-1} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+3} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+6} minecraft:redstone_block",
            f"setblock {ox-1} {oy} {oz+9} minecraft:redstone_block",
        ]
    )
    srv.step(4)
    disp_misc_pulse1 = {
        "blocks": srv.query_blocks(
            [
                ("fire_target", ox + 1, oy, oz, ["minecraft:air", "minecraft:fire"]),
                ("tnt_block_target", ox + 1, oy, oz + 3, ["minecraft:air", "minecraft:tnt"]),
                ("wheat", ox + 1, oy, oz + 9, [f"minecraft:wheat[age={a}]" for a in range(8)]),
            ]
        ),
        "flint_fire_items": srv.query_items(ox, oy, oz),
        "flint_tnt_items": srv.query_items(ox, oy, oz + 3),
        "tnt_item_disp": srv.query_items(ox, oy, oz + 6),
        "bonemeal_disp": srv.query_items(ox, oy, oz + 9),
        "flint_primed_tnt_count": srv.query_entity_count(ox + 1.5, oy + 0.5, oz + 3.5, 2.5, "minecraft:tnt"),
        "item_primed_tnt_count": srv.query_entity_count(ox + 1.5, oy + 0.5, oz + 6.5, 2.5, "minecraft:tnt"),
    }
    # Second bone meal pulse on max-age wheat[age=7] -> must NOT consume bone_meal!
    srv.sync([f"setblock {ox-1} {oy} {oz+9} minecraft:air"])
    srv.step(1)
    srv.sync([f"setblock {ox-1} {oy} {oz+9} minecraft:redstone_block"])
    srv.step(4)
    disp_bonemeal_pulse2 = {
        "wheat": srv.query_blocks(
            [("wheat", ox + 1, oy, oz + 9, [f"minecraft:wheat[age={a}]" for a in range(8)])]
        )["wheat"],
        "bonemeal_disp": srv.query_items(ox, oy, oz + 9),
    }
    # Kill primed TNT before it explodes
    srv.sync(["kill @e[type=minecraft:tnt]"])
    scenarios["dispenser_flint_tnt_bonemeal"] = {
        "origin": [ox, oy, oz],
        "pulse1": disp_misc_pulse1,
        "bonemeal_max_age_pulse2": disp_bonemeal_pulse2,
    }

    # ------------------------------------------------------------------
    # 15. Copper bulb toggle & comparator output
    # ------------------------------------------------------------------
    ox, oy, oz = 34, 100, 50
    build_floor(srv, ox - 2, oy - 1, oz - 1, ox + 5, oz + 1)
    srv.sync(
        [
            f"setblock {ox} {oy} {oz} minecraft:copper_bulb[lit=false,powered=false]",
            f"setblock {ox+1} {oy} {oz} minecraft:comparator[facing=west,mode=compare,powered=false]",
            f"setblock {ox+2} {oy} {oz} minecraft:redstone_wire[east=side,west=side,north=none,south=none]",
        ]
    )
    bulb_cands = [
        "minecraft:copper_bulb[lit=false,powered=false]",
        "minecraft:copper_bulb[lit=false,powered=true]",
        "minecraft:copper_bulb[lit=true,powered=false]",
        "minecraft:copper_bulb[lit=true,powered=true]",
    ]
    # Rising edge 1: check immediately (0 ticks) AND after 3 ticks
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:redstone_block"])
    bulb_rise1_t0 = srv.query_blocks([("bulb", ox, oy, oz, bulb_cands)])["bulb"]
    srv.step(3)
    bulb_rise1_t3 = {
        "bulb": srv.query_blocks([("bulb", ox, oy, oz, bulb_cands)])["bulb"],
        "comp_signal": srv.query_comparator_signal(ox + 1, oy, oz),
        "dust_power": srv.query_wire_powers([("dust", ox + 2, oy, oz)])["dust"],
    }
    # Falling edge 1
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:air"])
    srv.step(3)
    bulb_fall1_t3 = {
        "bulb": srv.query_blocks([("bulb", ox, oy, oz, bulb_cands)])["bulb"],
        "comp_signal": srv.query_comparator_signal(ox + 1, oy, oz),
        "dust_power": srv.query_wire_powers([("dust", ox + 2, oy, oz)])["dust"],
    }
    # Rising edge 2 -> toggles lit=false
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:redstone_block"])
    srv.step(3)
    bulb_rise2_t3 = {
        "bulb": srv.query_blocks([("bulb", ox, oy, oz, bulb_cands)])["bulb"],
        "comp_signal": srv.query_comparator_signal(ox + 1, oy, oz),
        "dust_power": srv.query_wire_powers([("dust", ox + 2, oy, oz)])["dust"],
    }
    # Falling edge 2
    srv.sync([f"setblock {ox-1} {oy} {oz} minecraft:air"])
    srv.step(3)
    bulb_fall2_t3 = {
        "bulb": srv.query_blocks([("bulb", ox, oy, oz, bulb_cands)])["bulb"],
        "comp_signal": srv.query_comparator_signal(ox + 1, oy, oz),
        "dust_power": srv.query_wire_powers([("dust", ox + 2, oy, oz)])["dust"],
    }
    scenarios["copper_bulb_toggle_and_comparator"] = {
        "origin": [ox, oy, oz],
        "rise1_t0": bulb_rise1_t0,
        "rise1_t3": bulb_rise1_t3,
        "fall1_t3": bulb_fall1_t3,
        "rise2_t3": bulb_rise2_t3,
        "fall2_t3": bulb_fall2_t3,
    }

    # ------------------------------------------------------------------
    # 16. Redstone torch burnout (classic 1-torch self-feedback loop)
    # ------------------------------------------------------------------
    ox, oy, oz = 50, 100, 50
    srv.sync(
        [
            f"setblock {ox} {oy} {oz+1} minecraft:stone",
            f"setblock {ox} {oy+1} {oz} minecraft:stone",
            f"setblock {ox} {oy} {oz} minecraft:redstone_wall_torch[facing=north,lit=true]",
            f"setblock {ox} {oy+1} {oz+1} minecraft:redstone_wire[north=side,south=side,east=side,west=side]",
        ]
    )
    torch_ticks = []
    for t in range(1, 46):
        srv.step(1)
        st = srv.query_blocks(
            [("torch", ox, oy, oz, ["minecraft:redstone_wall_torch[lit=false]", "minecraft:redstone_wall_torch[lit=true]"])]
        )["torch"]
        torch_ticks.append({"t": t, "lit": 1 if "true" in st else 0})
    scenarios["redstone_torch_burnout"] = {
        "origin": [ox, oy, oz],
        "ticks": torch_ticks,
    }

    # ------------------------------------------------------------------
    # 17. Block update order: simultaneous competing pistons around 1 redstone_block
    #     Tests Vanilla NeighborUpdater.UPDATE_ORDER = [WEST, EAST, DOWN, UP, NORTH, SOUTH]
    # ------------------------------------------------------------------
    ox, oy, oz = 2, 115, 2
    srv.sync(
        [
            # Pair 1: WEST (ox-1,oy,oz facing south) vs SOUTH (ox,oy,oz+1 facing west) -> contest (ox-1,oy,oz+1)
            f"setblock {ox-1} {oy} {oz} minecraft:piston[facing=south,extended=false]",
            f"setblock {ox} {oy} {oz+1} minecraft:piston[facing=west,extended=false]",
            # Pair 2: EAST (ox+7,oy,oz facing north) vs NORTH (ox+6,oy,oz-1 facing east) -> contest (ox+7,oy,oz-1)
            f"setblock {ox+7} {oy} {oz} minecraft:piston[facing=north,extended=false]",
            f"setblock {ox+6} {oy} {oz-1} minecraft:piston[facing=east,extended=false]",
            # Pair 3: DOWN (ox+12,oy-1,oz facing north) vs NORTH (ox+12,oy,oz-1 facing down) -> contest (ox+12,oy-1,oz-1)
            f"setblock {ox+12} {oy-1} {oz} minecraft:piston[facing=north,extended=false]",
            f"setblock {ox+12} {oy} {oz-1} minecraft:piston[facing=down,extended=false]",
        ]
    )
    srv.sync(
        [
            f"setblock {ox} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox+6} {oy} {oz} minecraft:redstone_block",
            f"setblock {ox+12} {oy} {oz} minecraft:redstone_block",
        ]
    )
    srv.step(5)
    update_order = srv.query_blocks(
        [
            ("pair1_west", ox - 1, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pair1_south", ox, oy, oz + 1, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pair2_east", ox + 7, oy, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pair2_north", ox + 6, oy, oz - 1, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pair3_down", ox + 12, oy - 1, oz, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
            ("pair3_north", ox + 12, oy, oz - 1, ["minecraft:piston[extended=false]", "minecraft:piston[extended=true]"]),
        ]
    )
    scenarios["block_update_order_pistons"] = {
        "origin": [ox, oy, oz],
        "result": update_order,
    }

    return scenarios


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture Vanilla 26.1 redstone golden oracle JSON")
    parser.add_argument("--java", default=DEFAULT_JAVA, help="Path to Java 25/26 executable")
    parser.add_argument("--jar", default=str(SERVER_JAR), help="Path to vanilla 26.1 server.jar")
    parser.add_argument("--output", default=str(DEFAULT_OUTPUT), help="Output golden JSON path")
    parser.add_argument("--port", type=int, default=SERVER_PORT, help="Loopback server port")
    parser.add_argument("--keep-tmp", action="store_true", help="Do not delete /tmp run directory")
    args = parser.parse_args()

    jar_path = pathlib.Path(args.jar).resolve()
    if not jar_path.exists():
        raise SystemExit(f"Vanilla 26.1 server JAR not found: {jar_path}")
    sha1 = hashlib.sha1(jar_path.read_bytes()).hexdigest()
    if sha1 != EXPECTED_JAR_SHA1:
        raise SystemExit(f"server.jar SHA-1 mismatch: {sha1} != {EXPECTED_JAR_SHA1}")

    run_dir = pathlib.Path(
        tempfile.mkdtemp(prefix=f"vanilla26_1_diff_redstone_{os.getpid()}_", dir="/tmp")
    )
    srv = VanillaServer(args.java, jar_path, run_dir, args.port)
    try:
        print(f"[capture] Starting Vanilla 26.1 server in {run_dir} on port {args.port}...", flush=True)
        srv.start()
        print("[capture] Server ready; freezing tick clock and forceloading test region...", flush=True)
        srv.sync(
            [
                "tick freeze",
                "gamerule random_tick_speed 0",
                "gamerule spawn_mobs false",
                "gamerule advance_weather false",
                "forceload add -16 -16 79 79",
            ]
        )
        srv.step(40)
        start_gt = srv.game_time()
        print(f"[capture] Running 17 scenarios starting at gameTime={start_gt}...", flush=True)
        scenarios = run_all_scenarios(srv)
        end_gt = srv.game_time()
        payload = {
            "version": "26.1",
            "jar_sha1": sha1,
            "scenario_count": len(scenarios),
            "start_game_time": start_gt,
            "end_game_time": end_gt,
            "scenarios": scenarios,
        }
        out_path = pathlib.Path(args.output).resolve()
        out_path.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"[capture] Wrote {len(scenarios)} scenarios to {out_path}", flush=True)
        return 0
    finally:
        print("[capture] Stopping Vanilla 26.1 server...", flush=True)
        srv.stop()
        if not args.keep_tmp:
            shutil.rmtree(run_dir, ignore_errors=True)
            print(f"[capture] Cleaned up {run_dir}", flush=True)
        else:
            print(f"[capture] Kept run dir: {run_dir}", flush=True)


if __name__ == "__main__":
    raise SystemExit(main())
