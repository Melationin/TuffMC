#!/usr/bin/env python3
"""Capture real Vanilla 26.1 golden oracle data for Entities, Combat, Physics,
Projectiles, Status Effects, Riding, and Item Merge.

Runs the actual Minecraft Java Edition 26.1 server (`server.jar`) inside an
isolated `/tmp/vanilla26_1_diff_entities_*` working directory with:
  - eula=true, online-mode=false, level-type=minecraft:flat
  - unique server-port=25612, rcon.port=25622
  - `/tick freeze` + `/tick rate 200` + deterministic `/tick step` verified via
    `/time query gametime`

Outputs structured golden JSON to `validation/vanilla26_1/golden_entities_26_1.json`.
"""

import argparse
import json
import os
import pathlib
import queue
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any, Dict, List, Optional


SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
DEFAULT_SERVER_JAR = SCRIPT_DIR / "server.jar"
DEFAULT_OUTPUT = SCRIPT_DIR / "golden_entities_26_1.json"
DEFAULT_JAVA = os.environ.get("JAVA_BIN", "/home/zhddsj/jdk25/bin/java")


def parse_snbt_value(raw: str) -> Any:
    """Parse common SNBT numeric/list/string outputs from `/data get entity`."""
    s = raw.strip()
    if s.startswith("[") and s.endswith("]"):
        inner = s[1:-1].strip()
        if not inner:
            return []
        parts: List[str] = []
        depth = 0
        in_str = False
        esc = False
        cur: List[str] = []
        for ch in inner:
            if esc:
                cur.append(ch)
                esc = False
                continue
            if ch == "\\" and in_str:
                cur.append(ch)
                esc = True
                continue
            if ch == '"':
                in_str = not in_str
                cur.append(ch)
                continue
            if not in_str:
                if ch in "[{":
                    depth += 1
                elif ch in "]}":
                    depth -= 1
                elif ch == "," and depth == 0:
                    parts.append("".join(cur).strip())
                    cur = []
                    continue
            cur.append(ch)
        if cur:
            parts.append("".join(cur).strip())
        return [parse_snbt_value(p) for p in parts]
    if s.startswith('"') and s.endswith('"'):
        return s[1:-1]
    if s == "true":
        return True
    if s == "false":
        return False
    if re.fullmatch(r"-?\d+[bBsSlL]", s):
        return int(s[:-1])
    if re.fullmatch(r"-?\d+", s):
        return int(s)
    if re.fullmatch(r"-?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?[fFdD]?", s):
        if s[-1] in "fFdD":
            return float(s[:-1])
        return float(s)
    return s


class VanillaServer:
    def __init__(self, server_jar: pathlib.Path, java_bin: str, port: int = 25612, rcon_port: int = 25622):
        self.server_jar = server_jar
        self.java_bin = java_bin
        self.port = port
        self.rcon_port = rcon_port
        self.workdir = pathlib.Path(tempfile.mkdtemp(prefix="vanilla26_1_diff_entities_", dir="/tmp"))
        self.proc: Optional[subprocess.Popen] = None
        self.lines: "queue.Queue[str]" = queue.Queue()
        self._sync_counter = 0
        self.server_version = "26.1"

    def start(self) -> None:
        (self.workdir / "eula.txt").write_text("eula=true\n", encoding="ascii")
        props = "\n".join([
            "server-ip=127.0.0.1",
            f"server-port={self.port}",
            "enable-rcon=false",
            f"rcon.port={self.rcon_port}",
            "online-mode=false",
            "level-type=minecraft\\:flat",
            "level-name=world",
            "gamemode=creative",
            "difficulty=normal",
            "spawn-animals=false",
            "spawn-monsters=false",
            "spawn-npcs=false",
            "allow-nether=false",
            "generate-structures=false",
            "spawn-protection=0",
            "view-distance=4",
            "simulation-distance=4",
            "max-players=1",
            "sync-chunk-writes=false",
            "enable-jmx-monitoring=false",
            "pause-when-empty-seconds=0",
            "",
        ])
        (self.workdir / "server.properties").write_text(props, encoding="ascii")

        for sub in ("versions", "libraries"):
            src = self.server_jar.parent / sub
            if src.exists():
                os.symlink(src, self.workdir / sub)

        cmd = [
            self.java_bin,
            "-Xms512M",
            "-Xmx2G",
            "-jar",
            str(self.server_jar),
            "nogui",
        ]
        self.proc = subprocess.Popen(
            cmd,
            cwd=str(self.workdir),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            encoding="utf-8",
            errors="replace",
        )

        def _reader() -> None:
            assert self.proc is not None and self.proc.stdout is not None
            for line in self.proc.stdout:
                self.lines.put(line.rstrip("\r\n"))

        threading.Thread(target=_reader, daemon=True).start()
        self._wait_for("Done (", timeout=240.0)

    def _wait_for(self, needle: str, timeout: float = 60.0) -> List[str]:
        collected: List[str] = []
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.proc is not None and self.proc.poll() is not None:
                raise RuntimeError(
                    f"Vanilla server exited prematurely ({self.proc.returncode}). Last lines:\n"
                    + "\n".join(collected[-30:])
                )
            try:
                line = self.lines.get(timeout=0.25)
            except queue.Empty:
                continue
            collected.append(line)
            m = re.search(r"Starting minecraft server version (\S+)", line)
            if m:
                self.server_version = m.group(1)
            if needle in line:
                return collected
        raise TimeoutError(
            f"Timed out waiting for '{needle}'. Last lines:\n" + "\n".join(collected[-30:])
        )

    def run_cmd(self, cmd: str, timeout: float = 30.0) -> List[str]:
        assert self.proc is not None and self.proc.stdin is not None
        self._sync_counter += 1
        marker = f"__SYNC_{self._sync_counter}__"
        self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.write(f"say {marker}\n")
        self.proc.stdin.flush()
        out = self._wait_for(marker, timeout=timeout)
        return [ln for ln in out if marker not in ln]

    def run_batch(self, cmds: List[str], timeout: float = 30.0) -> List[str]:
        assert self.proc is not None and self.proc.stdin is not None
        self._sync_counter += 1
        marker = f"__SYNC_{self._sync_counter}__"
        for cmd in cmds:
            self.proc.stdin.write(cmd + "\n")
        self.proc.stdin.write(f"say {marker}\n")
        self.proc.stdin.flush()
        out = self._wait_for(marker, timeout=timeout)
        return [ln for ln in out if marker not in ln]

    def query_gametime(self) -> int:
        lines = self.run_cmd("time query gametime")
        for ln in reversed(lines):
            m = re.search(r"The (?:game )?time is (\d+)", ln)
            if m:
                return int(m.group(1))
        raise RuntimeError(f"Failed to parse gametime from: {lines}")

    def step(self, ticks: int) -> int:
        if ticks <= 0:
            return self.query_gametime()
        t0 = self.query_gametime()
        target = t0 + ticks
        out = self.run_cmd(f"tick step {ticks}")
        deadline = time.monotonic() + max(15.0, ticks * 0.1 + 5.0)
        while time.monotonic() < deadline:
            now = self.query_gametime()
            if now >= target:
                if now != target:
                    raise RuntimeError(f"Overshot tick step: expected {target}, got {now} (step out={out})")
                return now
            time.sleep(0.01)
        raise TimeoutError(f"Timed out waiting for gametime {target} (started at {t0}, out={out})")

    def data_get(self, selector: str, path: str) -> Any:
        lines = self.run_cmd(f"data get entity {selector} {path}")
        for ln in reversed(lines):
            if "No entity was found" in ln or "Found no elements matching" in ln:
                return None
            m = re.search(r"has the following entity data:\s*(.*)$", ln)
            if m:
                return parse_snbt_value(m.group(1))
        return None

    def entity_exists(self, selector: str) -> bool:
        lines = self.run_cmd(f"execute if entity {selector} run say __EXISTS_YES__")
        return any("__EXISTS_YES__" in ln for ln in lines)

    def count_entities(self, selector: str) -> int:
        lines = self.run_cmd(f"execute if entity {selector}")
        for ln in reversed(lines):
            m = re.search(r"Test passed[.,]\s*[Cc]ount:\s*(\d+)", ln)
            if m:
                return int(m.group(1))
            if "Test failed" in ln:
                return 0
        return 0

    def check_block(self, x: int, y: int, z: int, block_spec: str) -> bool:
        lines = self.run_cmd(f"execute if block {x} {y} {z} {block_spec} run say __BLK_MATCH__")
        return any("__BLK_MATCH__" in ln for ln in lines)

    def stop(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            try:
                assert self.proc.stdin is not None
                self.proc.stdin.write("stop\n")
                self.proc.stdin.flush()
                self.proc.wait(timeout=30.0)
            except Exception:
                self.proc.kill()
                self.proc.wait(timeout=10.0)
        shutil.rmtree(self.workdir, ignore_errors=True)


def reset_arena(srv: VanillaServer) -> None:
    """Clear all non-player entities completely (including dying mobs) and rebuild stone floor at y=63."""
    srv.run_batch([
        "tp @e[type=!minecraft:player] 0 -500 0",
        "kill @e[type=!minecraft:player]",
    ])
    # Step 25 ticks so any dying living entities complete their 20-tick deathTime and are fully discarded.
    srv.step(25)
    out = srv.run_batch([
        "kill @e[type=!minecraft:player]",
        # Keep each /fill well below vanilla's 32,768 block command limit (31*22*13 = 8,866).
        "fill -6 64 -6 24 85 6 minecraft:air",
        "fill -6 86 -6 24 110 6 minecraft:air",
        "fill -6 63 -6 24 63 6 minecraft:stone",
        "fill -6 62 -6 24 62 6 minecraft:stone",
    ])
    for ln in out:
        if "Too many blocks" in ln or "Unknown" in ln:
            raise RuntimeError(f"reset_arena command error: {ln}")


def capture_trajectory(
    srv: VanillaServer,
    summon_cmd: str,
    ticks: List[int],
    extra_fields: List[str],
    selector: str,
) -> Dict[str, Any]:
    srv.run_cmd(summon_cmd)
    samples: List[Dict[str, Any]] = []
    cur_tick = 0
    for target_tick in ticks:
        delta = target_tick - cur_tick
        if delta > 0:
            srv.step(delta)
            cur_tick = target_tick
        exists = srv.entity_exists(selector)
        entry: Dict[str, Any] = {"tick": cur_tick, "exists": exists}
        if exists:
            entry["pos"] = srv.data_get(selector, "Pos")
            entry["motion"] = srv.data_get(selector, "Motion")
            entry["on_ground"] = bool(srv.data_get(selector, "OnGround"))
            for field in extra_fields:
                entry[field] = srv.data_get(selector, field)
        samples.append(entry)
    return {"samples": samples}


def capture_all(srv: VanillaServer) -> Dict[str, Any]:
    srv.run_batch([
        "tick freeze",
        "tick rate 200",
        "forceload add -32 -32 32 32",
        "time set 6000",
    ])
    # Warm up 25 ticks so all 25 forceloaded chunks [-2..2, -2..2] reach ENTITY_TICKING state.
    srv.step(25)

    scenarios: Dict[str, Any] = {}

    # 1. Item entity trajectory (air gravity -0.04, drag 0.98)
    print("[capture] 1/19 item_trajectory", flush=True)
    reset_arena(srv)
    scenarios["item_trajectory"] = {
        "description": "Item entity free-fall trajectory in open air over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 80.0, 0.5], "motion": [0.2, 0.3, -0.1], "item": "minecraft:stone", "count": 1},
        **capture_trajectory(
            srv,
            'summon minecraft:item 0.5 80.0 0.5 {Tags:["s01"],Item:{id:"minecraft:stone",count:1},Motion:[0.2d,0.3d,-0.1d],PickupDelay:32767s}',
            [1, 5, 10, 20],
            ["Age"],
            "@e[tag=s01,limit=1]",
        ),
    }

    # 2. Primed TNT trajectory + fuse countdown
    print("[capture] 2/19 tnt_trajectory", flush=True)
    reset_arena(srv)
    scenarios["tnt_trajectory"] = {
        "description": "Primed TNT motion and fuse countdown over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 80.0, 0.5], "motion": [0.15, 0.2, 0.0], "fuse": 80},
        **capture_trajectory(
            srv,
            'summon minecraft:tnt 0.5 80.0 0.5 {Tags:["s02"],fuse:80s,Motion:[0.15d,0.2d,0.0d]}',
            [1, 5, 10, 20],
            ["fuse"],
            "@e[tag=s02,limit=1]",
        ),
    }

    # 3. Falling block onto solid stone floor
    print("[capture] 3/19 falling_block_solid", flush=True)
    reset_arena(srv)
    fb_solid = capture_trajectory(
        srv,
        'summon minecraft:falling_block 0.5 70.0 0.5 {Tags:["s03"],BlockState:{Name:"minecraft:sand"},Time:1,Motion:[0.0d,0.0d,0.0d]}',
        [1, 5, 10, 20],
        ["Time"],
        "@e[tag=s03,limit=1]",
    )
    fb_solid["final_block_is_sand"] = srv.check_block(0, 64, 0, "minecraft:sand")
    fb_solid["dropped_item_count"] = srv.count_entities("@e[type=minecraft:item]")
    scenarios["falling_block_solid"] = {
        "description": "Falling sand block from y=70 landing on solid stone floor at y=63",
        "initial": {"pos": [0.5, 70.0, 0.5], "block": "minecraft:sand", "time": 1},
        **fb_solid,
    }

    # 4. Falling block onto torch (breaks into item)
    print("[capture] 4/19 falling_block_torch", flush=True)
    reset_arena(srv)
    srv.run_cmd("setblock 0 64 0 minecraft:torch")
    srv.run_cmd(
        'summon minecraft:falling_block 0.5 67.0 0.5 {Tags:["s04"],BlockState:{Name:"minecraft:sand"},Time:1,DropItem:1b,Motion:[0.0d,0.0d,0.0d]}'
    )
    srv.step(20)
    scenarios["falling_block_torch"] = {
        "description": "Falling sand block onto a torch breaks into dropped sand item",
        "initial": {"pos": [0.5, 67.0, 0.5], "target_block": "minecraft:torch"},
        "falling_block_exists": srv.entity_exists("@e[tag=s04,limit=1]"),
        "torch_preserved": srv.check_block(0, 64, 0, "minecraft:torch"),
        "above_is_air": srv.check_block(0, 65, 0, "minecraft:air"),
        "dropped_item_count": srv.count_entities("@e[type=minecraft:item]"),
        "dropped_item_id": srv.data_get("@e[type=minecraft:item,limit=1]", "Item.id"),
        "dropped_item_stack_count": srv.data_get("@e[type=minecraft:item,limit=1]", "Item.count"),
    }

    # 5. Falling block onto bottom stone slab (breaks into item)
    print("[capture] 5/19 falling_block_slab", flush=True)
    reset_arena(srv)
    srv.run_cmd("setblock 0 64 0 minecraft:stone_slab[type=bottom]")
    srv.run_cmd(
        'summon minecraft:falling_block 0.5 67.0 0.5 {Tags:["s05"],BlockState:{Name:"minecraft:sand"},Time:1,DropItem:1b,Motion:[0.0d,0.0d,0.0d]}'
    )
    srv.step(20)
    scenarios["falling_block_slab"] = {
        "description": "Falling sand block onto bottom stone slab breaks into dropped sand item",
        "initial": {"pos": [0.5, 67.0, 0.5], "target_block": "minecraft:stone_slab[type=bottom]"},
        "falling_block_exists": srv.entity_exists("@e[tag=s05,limit=1]"),
        "slab_preserved": srv.check_block(0, 64, 0, "minecraft:stone_slab[type=bottom]"),
        "above_is_air": srv.check_block(0, 65, 0, "minecraft:air"),
        "dropped_item_count": srv.count_entities("@e[type=minecraft:item]"),
        "dropped_item_id": srv.data_get("@e[type=minecraft:item,limit=1]", "Item.id"),
        "dropped_item_stack_count": srv.data_get("@e[type=minecraft:item,limit=1]", "Item.count"),
    }

    # 6. Arrow trajectory
    print("[capture] 6/19 arrow_trajectory", flush=True)
    reset_arena(srv)
    scenarios["arrow_trajectory"] = {
        "description": "Arrow trajectory in open air (gravity -0.05, drag 0.99) over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 100.0, 0.5], "motion": [0.8, 0.4, 0.0]},
        **capture_trajectory(
            srv,
            'summon minecraft:arrow 0.5 100.0 0.5 {Tags:["s06"],Motion:[0.8d,0.4d,0.0d]}',
            [1, 5, 10, 20],
            ["inGround"],
            "@e[tag=s06,limit=1]",
        ),
    }

    # 7. Snowball trajectory
    print("[capture] 7/19 snowball_trajectory", flush=True)
    reset_arena(srv)
    scenarios["snowball_trajectory"] = {
        "description": "Snowball trajectory in open air (gravity -0.03, drag 0.99) over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 100.0, 0.5], "motion": [0.6, 0.3, -0.2]},
        **capture_trajectory(
            srv,
            'summon minecraft:snowball 0.5 100.0 0.5 {Tags:["s07"],Motion:[0.6d,0.3d,-0.2d]}',
            [1, 5, 10, 20],
            [],
            "@e[tag=s07,limit=1]",
        ),
    }

    # 8. Ender pearl trajectory
    print("[capture] 8/19 ender_pearl_trajectory", flush=True)
    reset_arena(srv)
    scenarios["ender_pearl_trajectory"] = {
        "description": "Ender pearl trajectory in open air (gravity -0.03, drag 0.99) over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 100.0, 0.5], "motion": [0.6, 0.3, 0.2]},
        **capture_trajectory(
            srv,
            'summon minecraft:ender_pearl 0.5 100.0 0.5 {Tags:["s08"],Motion:[0.6d,0.3d,0.2d]}',
            [1, 5, 10, 20],
            [],
            "@e[tag=s08,limit=1]",
        ),
    }

    # 9. Minecart on flat rail
    print("[capture] 9/19 minecart_flat_rail", flush=True)
    reset_arena(srv)
    srv.run_cmd("fill -2 64 0 22 64 0 minecraft:rail[shape=east_west]")
    scenarios["minecart_flat_rail"] = {
        "description": "Minecart coasting on flat east-west rail over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 64.0625, 0.5], "motion": [0.3, 0.0, 0.0]},
        **capture_trajectory(
            srv,
            'summon minecraft:minecart 0.5 64.0625 0.5 {Tags:["s09"],Motion:[0.3d,0.0d,0.0d]}',
            [1, 5, 10, 20],
            [],
            "@e[tag=s09,limit=1]",
        ),
    }

    # 10. Minecart on powered rail
    print("[capture] 10/19 minecart_powered_rail", flush=True)
    reset_arena(srv)
    srv.run_batch([
        "fill -2 63 0 22 63 0 minecraft:redstone_block",
        "fill -2 64 0 22 64 0 minecraft:powered_rail[powered=true,shape=east_west]",
    ])
    scenarios["minecart_powered_rail"] = {
        "description": "Minecart accelerating on powered rail over ticks 1, 5, 10, 20",
        "initial": {"pos": [0.5, 64.0625, 0.5], "motion": [0.05, 0.0, 0.0]},
        **capture_trajectory(
            srv,
            'summon minecraft:minecart 0.5 64.0625 0.5 {Tags:["s10"],Motion:[0.05d,0.0d,0.0d]}',
            [1, 5, 10, 20],
            [],
            "@e[tag=s10,limit=1]",
        ),
    }

    # 11. Minecart descending a slope rail
    print("[capture] 11/19 minecart_slope_rail", flush=True)
    reset_arena(srv)
    srv.run_batch([
        "setblock -1 66 0 minecraft:stone",
        "setblock -1 65 0 minecraft:stone",
        "setblock -1 64 0 minecraft:stone",
        "setblock 0 65 0 minecraft:stone",
        "setblock 0 64 0 minecraft:stone",
        "setblock 1 64 0 minecraft:stone",
        "setblock -1 67 0 minecraft:rail[shape=east_west]",
        "setblock 0 66 0 minecraft:rail[shape=ascending_west]",
        "setblock 1 65 0 minecraft:rail[shape=ascending_west]",
        "setblock 2 64 0 minecraft:rail[shape=ascending_west]",
        "fill 3 64 0 20 64 0 minecraft:rail[shape=east_west]",
    ])
    scenarios["minecart_slope_rail"] = {
        "description": "Minecart rolling from rest down an ascending_west slope rail toward +X",
        "initial": {"pos": [0.5, 66.0625, 0.5], "motion": [0.0, 0.0, 0.0]},
        **capture_trajectory(
            srv,
            'summon minecraft:minecart 0.5 66.0625 0.5 {Tags:["s11"],Motion:[0.0d,0.0d,0.0d]}',
            [1, 5, 10, 20],
            [],
            "@e[tag=s11,limit=1]",
        ),
    }

    # 12. Combat: Armor & Magic bypass
    print("[capture] 12/19 combat_armor_and_magic", flush=True)
    armor_cases: Dict[str, Any] = {}

    # 12a: Full diamond armor (20 armor, 8 toughness), 10.0 player_attack damage
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s12a"],NoAI:1b,Health:20.0f}',
        "item replace entity @e[tag=s12a,limit=1] armor.head with minecraft:diamond_helmet",
        "item replace entity @e[tag=s12a,limit=1] armor.chest with minecraft:diamond_chestplate",
        "item replace entity @e[tag=s12a,limit=1] armor.legs with minecraft:diamond_leggings",
        "item replace entity @e[tag=s12a,limit=1] armor.feet with minecraft:diamond_boots",
    ])
    srv.step(1)
    srv.run_cmd("damage @e[tag=s12a,limit=1] 10 minecraft:player_attack")
    armor_cases["diamond_full_10_physical"] = {
        "initial_health": 20.0,
        "damage": 10.0,
        "damage_type": "minecraft:player_attack",
        "health_after": srv.data_get("@e[tag=s12a,limit=1]", "Health"),
    }

    # 12b: Partial iron armor (chest 6 + legs 5 = 11 armor, 0 toughness), 8.0 player_attack
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s12b"],NoAI:1b,Health:20.0f}',
        "item replace entity @e[tag=s12b,limit=1] armor.chest with minecraft:iron_chestplate",
        "item replace entity @e[tag=s12b,limit=1] armor.legs with minecraft:iron_leggings",
    ])
    srv.step(1)
    srv.run_cmd("damage @e[tag=s12b,limit=1] 8 minecraft:player_attack")
    armor_cases["iron_partial_8_physical"] = {
        "initial_health": 20.0,
        "damage": 8.0,
        "damage_type": "minecraft:player_attack",
        "health_after": srv.data_get("@e[tag=s12b,limit=1]", "Health"),
    }

    # 12c: Full diamond armor taking 6.0 magic damage (bypasses armor)
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s12c"],NoAI:1b,Health:20.0f}',
        "item replace entity @e[tag=s12c,limit=1] armor.head with minecraft:diamond_helmet",
        "item replace entity @e[tag=s12c,limit=1] armor.chest with minecraft:diamond_chestplate",
        "item replace entity @e[tag=s12c,limit=1] armor.legs with minecraft:diamond_leggings",
        "item replace entity @e[tag=s12c,limit=1] armor.feet with minecraft:diamond_boots",
    ])
    srv.step(1)
    srv.run_cmd("damage @e[tag=s12c,limit=1] 6 minecraft:magic")
    armor_cases["diamond_full_6_magic"] = {
        "initial_health": 20.0,
        "damage": 6.0,
        "damage_type": "minecraft:magic",
        "health_after": srv.data_get("@e[tag=s12c,limit=1]", "Health"),
    }
    scenarios["combat_armor_and_magic"] = {
        "description": "CombatRules armor/toughness absorption and magic bypass",
        "cases": armor_cases,
    }

    # 13. Combat: Protection IV & Feather Falling IV enchantments
    print("[capture] 13/19 combat_enchantments", flush=True)
    ench_cases: Dict[str, Any] = {}

    # 13a: Diamond chestplate Protection IV (armor=8, toughness=2, EPF=4) vs 10.0 player_attack
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s13a"],NoAI:1b,Health:20.0f}',
        'item replace entity @e[tag=s13a,limit=1] armor.chest with minecraft:diamond_chestplate[minecraft:enchantments={"minecraft:protection":4}]',
    ])
    srv.step(1)
    srv.run_cmd("damage @e[tag=s13a,limit=1] 10 minecraft:player_attack")
    ench_cases["diamond_chest_prot4_10_physical"] = {
        "initial_health": 20.0,
        "damage": 10.0,
        "damage_type": "minecraft:player_attack",
        "health_after": srv.data_get("@e[tag=s13a,limit=1]", "Health"),
    }

    # 13b: Diamond boots Feather Falling IV (EPF=12 for fall) vs 10.0 fall damage
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s13b"],NoAI:1b,Health:20.0f}',
        'item replace entity @e[tag=s13b,limit=1] armor.feet with minecraft:diamond_boots[minecraft:enchantments={"minecraft:feather_falling":4}]',
    ])
    srv.step(1)
    srv.run_cmd("damage @e[tag=s13b,limit=1] 10 minecraft:fall")
    ench_cases["diamond_boots_ff4_10_fall"] = {
        "initial_health": 20.0,
        "damage": 10.0,
        "damage_type": "minecraft:fall",
        "health_after": srv.data_get("@e[tag=s13b,limit=1]", "Health"),
    }

    # 13c: Full diamond armor all Protection IV (armor=20, toughness=8, EPF=16) vs 12.0 player_attack
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s13c"],NoAI:1b,Health:20.0f}',
        'item replace entity @e[tag=s13c,limit=1] armor.head with minecraft:diamond_helmet[minecraft:enchantments={"minecraft:protection":4}]',
        'item replace entity @e[tag=s13c,limit=1] armor.chest with minecraft:diamond_chestplate[minecraft:enchantments={"minecraft:protection":4}]',
        'item replace entity @e[tag=s13c,limit=1] armor.legs with minecraft:diamond_leggings[minecraft:enchantments={"minecraft:protection":4}]',
        'item replace entity @e[tag=s13c,limit=1] armor.feet with minecraft:diamond_boots[minecraft:enchantments={"minecraft:protection":4}]',
    ])
    srv.step(1)
    srv.run_cmd("damage @e[tag=s13c,limit=1] 12 minecraft:player_attack")
    ench_cases["diamond_full_prot4_12_physical"] = {
        "initial_health": 20.0,
        "damage": 12.0,
        "damage_type": "minecraft:player_attack",
        "health_after": srv.data_get("@e[tag=s13c,limit=1]", "Health"),
    }
    scenarios["combat_enchantments"] = {
        "description": "Protection IV and Feather Falling IV enchantment damage reduction",
        "cases": ench_cases,
    }

    # 14. Combat: Resistance, Absorption, and Invulnerability hurt-time window
    print("[capture] 14/19 combat_resistance_absorption_invuln", flush=True)
    res_abs_inv: Dict[str, Any] = {}

    # 14a: Resistance II (amp 1 -> 40% reduction) vs 10.0 generic damage
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s14a"],NoAI:1b,Health:20.0f}',
        "effect give @e[tag=s14a,limit=1] minecraft:resistance 10 1 true",
    ])
    srv.run_cmd("damage @e[tag=s14a,limit=1] 10 minecraft:generic")
    res_abs_inv["resistance_amp1_10_generic"] = {
        "initial_health": 20.0,
        "damage": 10.0,
        "health_after": srv.data_get("@e[tag=s14a,limit=1]", "Health"),
    }

    # 14b: Absorption I (amp 0 -> 4.0 absorption) vs 6.0 generic damage
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s14b"],NoAI:1b,Health:20.0f}',
        "effect give @e[tag=s14b,limit=1] minecraft:absorption 10 0 true",
    ])
    abs_before = srv.data_get("@e[tag=s14b,limit=1]", "AbsorptionAmount")
    srv.run_cmd("damage @e[tag=s14b,limit=1] 6 minecraft:generic")
    res_abs_inv["absorption_amp0_6_generic"] = {
        "initial_health": 20.0,
        "absorption_before": abs_before,
        "damage": 6.0,
        "health_after": srv.data_get("@e[tag=s14b,limit=1]", "Health"),
        "absorption_after": srv.data_get("@e[tag=s14b,limit=1]", "AbsorptionAmount"),
    }

    # 14c: Invulnerability hurt-time window
    reset_arena(srv)
    srv.run_cmd('summon minecraft:villager 0.5 64.0 0.5 {Tags:["s14c"],NoAI:1b,Health:20.0f}')
    srv.run_cmd("damage @e[tag=s14c,limit=1] 6 minecraft:generic")
    h1 = srv.data_get("@e[tag=s14c,limit=1]", "Health")
    ht1 = srv.data_get("@e[tag=s14c,limit=1]", "HurtTime")
    srv.step(2)
    ht_after_2 = srv.data_get("@e[tag=s14c,limit=1]", "HurtTime")
    srv.run_cmd("damage @e[tag=s14c,limit=1] 4 minecraft:generic")
    h2_weaker = srv.data_get("@e[tag=s14c,limit=1]", "Health")
    srv.run_cmd("damage @e[tag=s14c,limit=1] 9 minecraft:generic")
    h3_stronger = srv.data_get("@e[tag=s14c,limit=1]", "Health")
    srv.step(12)
    srv.run_cmd("damage @e[tag=s14c,limit=1] 4 minecraft:generic")
    h4_after_window = srv.data_get("@e[tag=s14c,limit=1]", "Health")
    res_abs_inv["invulnerability_window"] = {
        "initial_health": 20.0,
        "after_hit1_6": {"health": h1, "hurt_time": ht1},
        "hurt_time_after_2_ticks": ht_after_2,
        "after_hit2_weaker_4": {"health": h2_weaker},
        "after_hit3_stronger_9": {"health": h3_stronger},
        "after_12_ticks_hit4_4": {"health": h4_after_window},
    }
    scenarios["combat_resistance_absorption_invuln"] = {
        "description": "Resistance effect, Absorption hearts, and invulnerability hurt-time window",
        "cases": res_abs_inv,
    }

    # 15. Combat: Fall damage formula (fallDistance - 3)
    # Note: Mobs with NoAI:1b skip LivingEntity.aiStep()/travel() in vanilla, so we drop a normal
    # mob (NoAI:0b) inside a 1x1 stone chimney so it falls vertically under real gravity!
    print("[capture] 15/19 combat_fall_damage", flush=True)
    fall_cases: Dict[str, Any] = {}
    for idx, (label, start_y, steps, boots) in enumerate([
        ("drop_3_blocks", 67.0, 25, False),
        ("drop_5_blocks", 69.0, 30, False),
        ("drop_10_blocks", 74.0, 40, False),
        ("drop_10_feather_falling4", 74.0, 40, True),
    ]):
        tag = f"s15_{idx}"
        reset_arena(srv)
        # Build 1x1 hollow stone shaft at (0, 64..78, 0) so mob cannot wander horizontally
        srv.run_batch([
            "fill -1 64 -1 1 78 1 minecraft:stone",
            "fill 0 64 0 0 78 0 minecraft:air",
            f'summon minecraft:villager 0.5 {start_y} 0.5 {{Tags:["{tag}"],Health:20.0f}}',
        ])
        if boots:
            srv.run_cmd(
                f'item replace entity @e[tag={tag},limit=1] armor.feet with minecraft:diamond_boots[minecraft:enchantments={{"minecraft:feather_falling":4}}]'
            )
        srv.step(steps)
        fall_cases[label] = {
            "start_y": start_y,
            "floor_y": 64.0,
            "steps": steps,
            "feather_falling_4": boots,
            "final_pos": srv.data_get(f"@e[tag={tag},limit=1]", "Pos"),
            "on_ground": bool(srv.data_get(f"@e[tag={tag},limit=1]", "OnGround")),
            "health_after": srv.data_get(f"@e[tag={tag},limit=1]", "Health"),
        }
    scenarios["combat_fall_damage"] = {
        "description": "Gravity fall inside 1x1 shaft onto y=64 stone floor testing safe fall distance 3 and fall damage formula",
        "cases": fall_cases,
    }

    # 16. Status effects: Poison (stops at 1 HP), Wither (kills), Regeneration
    print("[capture] 16/19 status_effects_ticking", flush=True)
    eff_cases: Dict[str, Any] = {}

    # 16a: Poison amp 1 (duration 200 ticks = 10s), start HP 5.0
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s16a"],NoAI:1b,Health:5.0f}',
        "effect give @e[tag=s16a,limit=1] minecraft:poison 10 1 true",
    ])
    poison_samples = []
    cur = 0
    for t in [1, 12, 24, 36, 48, 60, 80, 100]:
        srv.step(t - cur)
        cur = t
        poison_samples.append({
            "tick": cur,
            "exists": srv.entity_exists("@e[tag=s16a,limit=1]"),
            "health": srv.data_get("@e[tag=s16a,limit=1]", "Health"),
        })
    eff_cases["poison_amp1_stops_at_1hp"] = {
        "initial_health": 5.0,
        "duration_ticks": 200,
        "amplifier": 1,
        "samples": poison_samples,
    }

    # 16b: Wither amp 1 (duration 200 ticks = 10s), start HP 4.0 -> kills and discards
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s16b"],NoAI:1b,Health:4.0f}',
        "effect give @e[tag=s16b,limit=1] minecraft:wither 10 1 true",
    ])
    wither_samples = []
    cur = 0
    for t in [1, 20, 40, 60, 80, 100, 120]:
        srv.step(t - cur)
        cur = t
        exists = srv.entity_exists("@e[tag=s16b,limit=1]")
        wither_samples.append({
            "tick": cur,
            "exists": exists,
            "health": srv.data_get("@e[tag=s16b,limit=1]", "Health") if exists else None,
            "death_time": srv.data_get("@e[tag=s16b,limit=1]", "DeathTime") if exists else None,
        })
    eff_cases["wither_amp1_kills"] = {
        "initial_health": 4.0,
        "duration_ticks": 200,
        "amplifier": 1,
        "samples": wither_samples,
    }

    # 16c: Regeneration amp 1 (duration 200 ticks = 10s), start HP 10.0
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:villager 0.5 64.0 0.5 {Tags:["s16c"],NoAI:1b,Health:10.0f}',
        "effect give @e[tag=s16c,limit=1] minecraft:regeneration 10 1 true",
    ])
    regen_samples = []
    cur = 0
    for t in [1, 25, 50, 75, 80]:
        srv.step(t - cur)
        cur = t
        regen_samples.append({
            "tick": cur,
            "health": srv.data_get("@e[tag=s16c,limit=1]", "Health"),
        })
    eff_cases["regeneration_amp1"] = {
        "initial_health": 10.0,
        "duration_ticks": 200,
        "amplifier": 1,
        "samples": regen_samples,
    }
    scenarios["status_effects_ticking"] = {
        "description": "Poison (stops at 1 HP), Wither (kills & removes), and Regeneration ticking",
        "cases": eff_cases,
    }

    # 17. Instant Health & Instant Damage: Normal living vs Undead inversion
    print("[capture] 17/19 instant_effects_normal_vs_undead", flush=True)
    inst_cases: Dict[str, Any] = {}

    # 17a: Normal mob (villager, HP 10)
    reset_arena(srv)
    srv.run_cmd('summon minecraft:villager 0.5 64.0 0.5 {Tags:["s17a"],NoAI:1b,Health:10.0f}')
    srv.run_cmd("effect give @e[tag=s17a,limit=1] minecraft:instant_health 1 0 true")
    srv.step(1)
    norm_after_heal = srv.data_get("@e[tag=s17a,limit=1]", "Health")
    srv.run_cmd("effect give @e[tag=s17a,limit=1] minecraft:instant_damage 1 0 true")
    srv.step(1)
    norm_after_harm = srv.data_get("@e[tag=s17a,limit=1]", "Health")
    inst_cases["normal_villager"] = {
        "entity_type": "minecraft:villager",
        "initial_health": 10.0,
        "after_instant_health_amp0": norm_after_heal,
        "after_instant_damage_amp0": norm_after_harm,
    }

    # 17b: Undead mob (husk - immune to sun, HP 10)
    reset_arena(srv)
    srv.run_cmd('summon minecraft:husk 0.5 64.0 0.5 {Tags:["s17b"],NoAI:1b,PersistenceRequired:1b,Health:10.0f}')
    srv.run_cmd("effect give @e[tag=s17b,limit=1] minecraft:instant_health 1 0 true")
    srv.step(1)
    husk_after_heal = srv.data_get("@e[tag=s17b,limit=1]", "Health")
    srv.run_cmd("effect give @e[tag=s17b,limit=1] minecraft:instant_damage 1 0 true")
    srv.step(1)
    husk_after_harm = srv.data_get("@e[tag=s17b,limit=1]", "Health")
    inst_cases["undead_husk"] = {
        "entity_type": "minecraft:husk",
        "initial_health": 10.0,
        "after_instant_health_amp0": husk_after_heal,
        "after_instant_damage_amp0": husk_after_harm,
    }

    # 17c: Undead mob (zombie under stone shade roof, HP 10)
    reset_arena(srv)
    srv.run_cmd("fill -2 68 -2 2 68 2 minecraft:stone")
    srv.run_cmd('summon minecraft:zombie 0.5 64.0 0.5 {Tags:["s17c"],NoAI:1b,PersistenceRequired:1b,Health:10.0f}')
    srv.run_cmd("effect give @e[tag=s17c,limit=1] minecraft:instant_health 1 0 true")
    srv.step(1)
    zombie_after_heal = srv.data_get("@e[tag=s17c,limit=1]", "Health")
    srv.run_cmd("effect give @e[tag=s17c,limit=1] minecraft:instant_damage 1 0 true")
    srv.step(1)
    zombie_after_harm = srv.data_get("@e[tag=s17c,limit=1]", "Health")
    inst_cases["undead_zombie"] = {
        "entity_type": "minecraft:zombie",
        "initial_health": 10.0,
        "after_instant_health_amp0": zombie_after_heal,
        "after_instant_damage_amp0": zombie_after_harm,
    }
    scenarios["instant_effects_normal_vs_undead"] = {
        "description": "Instant Health and Instant Damage on normal vs undead mobs",
        "cases": inst_cases,
    }

    # 18. Riding: /ride mount & dismount on moving minecart
    print("[capture] 18/19 riding_mount_dismount", flush=True)
    reset_arena(srv)
    srv.run_batch([
        "fill -2 64 0 18 64 0 minecraft:rail[shape=east_west]",
        'summon minecraft:minecart 0.5 64.0625 0.5 {Tags:["s18_veh"],Motion:[0.2d,0.0d,0.0d]}',
        'summon minecraft:villager 0.5 64.0 2.5 {Tags:["s18_rid"],NoAI:1b}',
        "ride @e[tag=s18_rid,limit=1] mount @e[tag=s18_veh,limit=1]",
    ])
    ride_samples = []
    cur = 0
    for t in [0, 1, 5, 10]:
        if t > cur:
            srv.step(t - cur)
            cur = t
        p_raw = srv.data_get("@e[tag=s18_veh,limit=1]", "Passengers")
        ride_samples.append({
            "tick": cur,
            "vehicle_pos": srv.data_get("@e[tag=s18_veh,limit=1]", "Pos"),
            "vehicle_motion": srv.data_get("@e[tag=s18_veh,limit=1]", "Motion"),
            "rider_pos": srv.data_get("@e[tag=s18_rid,limit=1]", "Pos"),
            "has_passengers": p_raw is not None and len(p_raw) > 0,
        })
    srv.run_cmd("ride @e[tag=s18_rid,limit=1] dismount")
    srv.step(1)
    p_after = srv.data_get("@e[tag=s18_veh,limit=1]", "Passengers")
    scenarios["riding_mount_dismount"] = {
        "description": "Villager mounting moving minecart on flat rail and dismounting via /ride",
        "initial": {
            "vehicle_pos": [0.5, 64.0625, 0.5],
            "vehicle_motion": [0.2, 0.0, 0.0],
            "rider_start_pos": [0.5, 64.0, 2.5],
        },
        "mounted_samples": ride_samples,
        "after_dismount_tick_1": {
            "vehicle_pos": srv.data_get("@e[tag=s18_veh,limit=1]", "Pos"),
            "rider_pos": srv.data_get("@e[tag=s18_rid,limit=1]", "Pos"),
            "has_passengers": p_after is not None and len(p_after) > 0,
        },
    }

    # 19. Item entity merge (close merges, far stays separate)
    # Note: PickupDelay must NOT be 32767 (vanilla ItemEntity.isMergable() returns false for 32767).
    print("[capture] 19/19 item_entity_merge", flush=True)
    reset_arena(srv)
    srv.run_batch([
        'summon minecraft:item 0.5 64.0 0.5 {Tags:["s19_close"],Item:{id:"minecraft:diamond",count:3},Motion:[0.0d,0.0d,0.0d],PickupDelay:40s}',
        'summon minecraft:item 0.9 64.0 0.5 {Tags:["s19_close"],Item:{id:"minecraft:diamond",count:5},Motion:[0.0d,0.0d,0.0d],PickupDelay:40s}',
        'summon minecraft:item 5.5 64.0 0.5 {Tags:["s19_far"],Item:{id:"minecraft:emerald",count:2},Motion:[0.0d,0.0d,0.0d],PickupDelay:40s}',
        'summon minecraft:item 8.0 64.0 0.5 {Tags:["s19_far"],Item:{id:"minecraft:emerald",count:4},Motion:[0.0d,0.0d,0.0d],PickupDelay:40s}',
    ])
    merge_samples = []
    cur = 0
    for t in [1, 5, 20, 40, 45]:
        srv.step(t - cur)
        cur = t
        close_cnt = srv.count_entities("@e[tag=s19_close]")
        far_cnt = srv.count_entities("@e[tag=s19_far]")
        merge_samples.append({
            "tick": cur,
            "close_entity_count": close_cnt,
            "close_first_stack_count": srv.data_get("@e[tag=s19_close,limit=1]", "Item.count"),
            "close_first_pos": srv.data_get("@e[tag=s19_close,limit=1]", "Pos"),
            "far_entity_count": far_cnt,
        })
    scenarios["item_entity_merge"] = {
        "description": "Nearby matching item entities (0.4 blocks apart) merge into 8; distant (2.5 blocks apart) do not merge",
        "initial": {
            "close_a": {"pos": [0.5, 64.0, 0.5], "item": "minecraft:diamond", "count": 3},
            "close_b": {"pos": [0.9, 64.0, 0.5], "item": "minecraft:diamond", "count": 5},
            "far_a": {"pos": [5.5, 64.0, 0.5], "item": "minecraft:emerald", "count": 2},
            "far_b": {"pos": [8.0, 64.0, 0.5], "item": "minecraft:emerald", "count": 4},
        },
        "samples": merge_samples,
    }

    return {
        "schema_version": 1,
        "minecraft_version": srv.server_version,
        "captured_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "source": "real vanilla 26.1 Java server (server.jar)",
        "scenario_count": len(scenarios),
        "scenarios": scenarios,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture Vanilla 26.1 entity/combat/effect golden data.")
    parser.add_argument("--server-jar", type=pathlib.Path, default=DEFAULT_SERVER_JAR)
    parser.add_argument("--java", type=str, default=DEFAULT_JAVA)
    parser.add_argument("--output", type=pathlib.Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--port", type=int, default=25612)
    parser.add_argument("--rcon-port", type=int, default=25622)
    args = parser.parse_args()

    if not args.server_jar.exists():
        print(f"ERROR: server jar not found: {args.server_jar}", file=sys.stderr)
        return 1

    srv = VanillaServer(args.server_jar, args.java, port=args.port, rcon_port=args.rcon_port)
    try:
        print(f"Starting Vanilla 26.1 server in {srv.workdir} ...", flush=True)
        srv.start()
        print(f"Server ready (version {srv.server_version}). Capturing scenarios...", flush=True)
        data = capture_all(srv)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        print(f"Wrote {data['scenario_count']} scenarios to {args.output}", flush=True)
        return 0
    finally:
        print("Stopping Vanilla 26.1 server and cleaning temp dir...", flush=True)
        srv.stop()


if __name__ == "__main__":
    raise SystemExit(main())
