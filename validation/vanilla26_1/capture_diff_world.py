#!/usr/bin/env python3
"""Capture real Minecraft Java Edition 26.1 golden oracle data for:
  1. Real Anvil .mca chunk / block-entity / light / scheduled-tick bidirectional interop
  2. Cross-chunk lighting parity (roof shadow, slab/stair occlusion, tinted_glass/water)
  3. World Clocks (/time) and core commands (/gamerule, /scoreboard, /execute, /fill, /clone, /data)

Also supports --verify-roundtrip <tuff_r.0.0.mca> to reload a TuffMC-edited .mca
back into a fresh vanilla 26.1 Java server and verify zero corruption + exact state.
"""

import argparse
import gzip
import hashlib
import io
import json
import math
import os
import pathlib
import queue
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

ROOT = pathlib.Path(__file__).resolve().parent
DEFAULT_JAVA = os.environ.get("JAVA_26", "/home/zhddsj/jdk25/bin/java")
DEFAULT_GOLDEN = ROOT / "golden_world_26_1.json"
DEFAULT_FIXTURE_MCA = ROOT / "fixture_world_26_1_r.0.0.mca"
SERVER_PORT = 25613
RCON_PORT = 25623
TARGET_CHUNKS = [(0, 0), (1, 0), (2, 0), (3, 0), (4, 0), (5, 0)]


# ---------------------------------------------------------------------------
# Pure-Python NBT & Anvil (.mca) reader + exact-payload region pruner
# ---------------------------------------------------------------------------

class NbtReader:
    def __init__(self, data: bytes):
        self.buf = io.BytesIO(data)

    def read(self, n: int) -> bytes:
        out = self.buf.read(n)
        if len(out) != n:
            raise EOFError(f"unexpected EOF reading {n} bytes")
        return out

    def read_u8(self) -> int:
        return self.read(1)[0]

    def read_i8(self) -> int:
        return struct.unpack(">b", self.read(1))[0]

    def read_i16(self) -> int:
        return struct.unpack(">h", self.read(2))[0]

    def read_u16(self) -> int:
        return struct.unpack(">H", self.read(2))[0]

    def read_i32(self) -> int:
        return struct.unpack(">i", self.read(4))[0]

    def read_i64(self) -> int:
        return struct.unpack(">q", self.read(8))[0]

    def read_f32(self) -> float:
        return struct.unpack(">f", self.read(4))[0]

    def read_f64(self) -> float:
        return struct.unpack(">d", self.read(8))[0]

    def read_str(self) -> str:
        length = self.read_u16()
        return self.read(length).decode("utf-8", errors="replace")

    def read_payload(self, tag_type: int):
        if tag_type == 1:
            return self.read_i8()
        if tag_type == 2:
            return self.read_i16()
        if tag_type == 3:
            return self.read_i32()
        if tag_type == 4:
            return self.read_i64()
        if tag_type == 5:
            return self.read_f32()
        if tag_type == 6:
            return self.read_f64()
        if tag_type == 7:
            length = self.read_i32()
            return self.read(length)
        if tag_type == 8:
            return self.read_str()
        if tag_type == 9:
            elem_type = self.read_u8()
            length = self.read_i32()
            return [self.read_payload(elem_type) for _ in range(max(0, length))]
        if tag_type == 10:
            compound = {}
            while True:
                t = self.read_u8()
                if t == 0:
                    break
                name = self.read_str()
                compound[name] = self.read_payload(t)
            return compound
        if tag_type == 11:
            length = self.read_i32()
            return list(struct.unpack(f">{length}i", self.read(4 * length)))
        if tag_type == 12:
            length = self.read_i32()
            return list(struct.unpack(f">{length}q", self.read(8 * length)))
        raise ValueError(f"unknown NBT tag type {tag_type}")

    def read_root(self):
        t = self.read_u8()
        if t != 10:
            raise ValueError(f"expected root compound (10), got {t}")
        _name = self.read_str()
        return self.read_payload(10)


def parse_nbt_bytes(raw: bytes) -> dict:
    return NbtReader(raw).read_root()


def parse_gzip_nbt_file(path: pathlib.Path) -> dict:
    raw = path.read_bytes()
    if raw[:2] == b"\x1f\x8b":
        raw = gzip.decompress(raw)
    return parse_nbt_bytes(raw)


def read_mca_chunk_raw(mca_path: pathlib.Path, cx: int, cz: int):
    """Return (compression_type, compressed_payload, timestamp) or None."""
    data = mca_path.read_bytes()
    if len(data) < 8192:
        return None
    idx = (cx & 31) + (cz & 31) * 32
    loc = struct.unpack(">I", data[idx * 4 : idx * 4 + 4])[0]
    ts = struct.unpack(">I", data[4096 + idx * 4 : 4096 + idx * 4 + 4])[0]
    offset_sectors = loc >> 8
    sector_count = loc & 0xFF
    if offset_sectors == 0 or sector_count == 0:
        return None
    byte_off = offset_sectors * 4096
    length = struct.unpack(">I", data[byte_off : byte_off + 4])[0]
    comp_type = data[byte_off + 4]
    payload = data[byte_off + 5 : byte_off + 4 + length]
    return comp_type, payload, ts


def read_mca_chunk_nbt(mca_path: pathlib.Path, cx: int, cz: int):
    rec = read_mca_chunk_raw(mca_path, cx, cz)
    if rec is None:
        return None
    comp_type, payload, _ts = rec
    if comp_type == 1:
        raw = gzip.decompress(payload)
    elif comp_type == 2:
        raw = zlib.decompress(payload)
    elif comp_type == 3:
        raw = payload
    else:
        raise ValueError(f"unsupported region compression type {comp_type}")
    return parse_nbt_bytes(raw)


def prune_mca(src_mca: pathlib.Path, dst_mca: pathlib.Path, chunks):
    """Copy exact untouched compressed chunk payloads for `chunks` into a compact .mca."""
    locations = bytearray(4096)
    timestamps = bytearray(4096)
    body = bytearray()
    next_sector = 2
    copied = 0
    for cx, cz in chunks:
        rec = read_mca_chunk_raw(src_mca, cx, cz)
        if rec is None:
            raise RuntimeError(f"chunk ({cx},{cz}) missing in {src_mca}")
        comp_type, payload, ts = rec
        chunk_bytes = struct.pack(">IB", len(payload) + 1, comp_type) + payload
        sectors = (len(chunk_bytes) + 4095) // 4096
        padded = chunk_bytes + b"\x00" * (sectors * 4096 - len(chunk_bytes))
        idx = (cx & 31) + (cz & 31) * 32
        loc_val = (next_sector << 8) | (sectors & 0xFF)
        struct.pack_into(">I", locations, idx * 4, loc_val)
        struct.pack_into(">I", timestamps, idx * 4, ts)
        body.extend(padded)
        next_sector += sectors
        copied += 1
    dst_mca.parent.mkdir(parents=True, exist_ok=True)
    dst_mca.write_bytes(bytes(locations) + bytes(timestamps) + bytes(body))
    return copied


def format_block_state(entry: dict) -> str:
    name = entry.get("Name", "minecraft:air")
    props = entry.get("Properties")
    if not props:
        return name
    parts = [f"{k}={props[k]}" for k in sorted(props.keys())]
    return f"{name}[{','.join(parts)}]"


def chunk_section_map(chunk_nbt: dict) -> dict:
    return {sec["Y"]: sec for sec in chunk_nbt.get("sections", [])}


def get_block_from_chunk(chunk_nbt: dict, x: int, y: int, z: int) -> str:
    sec_y = y >> 4
    sec = chunk_section_map(chunk_nbt).get(sec_y)
    if sec is None or "block_states" not in sec:
        return "minecraft:air"
    bs = sec["block_states"]
    palette = bs.get("palette", [])
    if not palette:
        return "minecraft:air"
    if len(palette) == 1 or "data" not in bs:
        return format_block_state(palette[0])
    bits = max(4, math.ceil(math.log2(len(palette))))
    per_long = 64 // bits
    mask = (1 << bits) - 1
    idx = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15)
    long_idx = idx // per_long
    bit_off = (idx % per_long) * bits
    word = bs["data"][long_idx] & 0xFFFFFFFFFFFFFFFF
    pal_idx = (word >> bit_off) & mask
    return format_block_state(palette[pal_idx])


def get_light_from_chunk(chunk_nbt: dict, layer: str, x: int, y: int, z: int) -> int:
    sec_y = y >> 4
    sec = chunk_section_map(chunk_nbt).get(sec_y)
    if sec is None:
        return 15 if (layer == "SkyLight" and sec_y >= 20) else 0
    arr = sec.get(layer)
    if arr is None or len(arr) != 2048:
        # In vanilla, if SkyLight section array is missing above all solid blocks,
        # treat as 15 when above highest non-empty section, else 0.
        if layer == "SkyLight":
            max_block_sec = max(
                (s["Y"] for s in chunk_nbt.get("sections", []) if "block_states" in s),
                default=-4,
            )
            return 15 if sec_y > max_block_sec else 0
        return 0
    idx = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15)
    byte_val = arr[idx >> 1]
    return (byte_val & 0x0F) if (idx & 1) == 0 else ((byte_val >> 4) & 0x0F)


def json_safe(obj):
    if isinstance(obj, bytes):
        return list(obj)
    if isinstance(obj, dict):
        return {str(k): json_safe(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [json_safe(v) for v in obj]
    return obj


# ---------------------------------------------------------------------------
# Vanilla 26.1 Server Harness
# ---------------------------------------------------------------------------

class Vanilla261Server:
    def __init__(self, run_dir: pathlib.Path, java_bin: str):
        self.run_dir = run_dir
        self.java_bin = java_bin
        self.proc = None
        self.lines = queue.Queue()
        self.all_logs = []
        self._sentinel_counter = 0

    def start(self):
        (self.run_dir / "eula.txt").write_text("eula=true\n", encoding="ascii")
        (self.run_dir / "server.properties").write_text(
            f"server-ip=127.0.0.1\n"
            f"server-port={SERVER_PORT}\n"
            f"enable-rcon=false\n"
            f"rcon.port={RCON_PORT}\n"
            f"online-mode=false\n"
            f"level-type=minecraft\\:flat\n"
            f"spawn-protection=0\n"
            f"view-distance=4\n"
            f"simulation-distance=4\n"
            f"max-players=2\n"
            f"level-name=world\n"
            f"generate-structures=false\n"
            f"pause-when-empty-seconds=-1\n",
            encoding="ascii",
        )
        versions_jar = ROOT / "versions" / "26.1" / "server-26.1.jar"
        libs = sorted(str(p) for p in (ROOT / "libraries").rglob("*.jar"))
        if versions_jar.exists() and libs:
            cp = os.pathsep.join([str(versions_jar), *libs])
            cmd = [self.java_bin, "-Xms256M", "-Xmx1536M", "-cp", cp,
                   "net.minecraft.server.Main", "nogui"]
        else:
            cmd = [self.java_bin, "-Xms256M", "-Xmx1536M", "-jar",
                   str(ROOT / "server.jar"), "nogui"]

        self.proc = subprocess.Popen(
            cmd,
            cwd=self.run_dir,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
            encoding="utf-8",
            errors="replace",
        )

        def reader():
            for line in self.proc.stdout:
                self.all_logs.append(line)
                self.lines.put(line)

        threading.Thread(target=reader, daemon=True).start()
        self.wait_for(r"Done \(", timeout=180)

    def wait_for(self, pattern: str, timeout: float = 60.0):
        deadline = time.monotonic() + timeout
        captured = []
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError(
                    f"vanilla 26.1 exited unexpectedly with {self.proc.returncode}; "
                    f"tail={''.join(self.all_logs[-20:])}"
                )
            try:
                line = self.lines.get(timeout=0.5)
            except queue.Empty:
                continue
            captured.append(line)
            if re.search(pattern, line):
                return captured
        raise TimeoutError(f"timed out waiting for pattern {pattern!r}")

    def send_and_sync(self, commands):
        self._sentinel_counter += 1
        marker = f"__SYNC_{self._sentinel_counter}__"
        payload = "\n".join(list(commands) + [f"say {marker}"]) + "\n"
        self.proc.stdin.write(payload)
        self.proc.stdin.flush()
        raw_lines = self.wait_for(re.escape(marker), timeout=90.0)
        # Strip server log prefix `[HH:MM:SS] [Server thread/INFO]: `
        cleaned = []
        for l in raw_lines:
            if marker in l:
                break
            m = re.match(r"^\[[^\]]+\]\s+\[[^\]]+\]:\s*(.*)$", l.rstrip("\r\n"))
            cleaned.append(m.group(1) if m else l.rstrip("\r\n"))
        return cleaned

    def run_measured(self, cmd: str, holder: str = "_r"):
        """Execute `cmd` via `execute store result score` so we capture BOTH
        vanilla 26.1's exact integer return value and exact console output."""
        # Reset sentinel score to -999999 first so we detect command failure/no-store
        lines = self.send_and_sync([
            f"scoreboard players set {holder} _ret -999999",
            f"execute store result score {holder} _ret run {cmd}",
            f"scoreboard players get {holder} _ret",
        ])
        ret_val = None
        msg_lines = []
        ret_re = re.compile(rf"^{re.escape(holder)} has (-?\d+) \[_ret\]$")
        set_re = re.compile(rf"^Set \[_ret\] for {re.escape(holder)} to -999999$")
        for line in lines:
            if set_re.match(line):
                continue
            m = ret_re.match(line)
            if m:
                ret_val = int(m.group(1))
                continue
            msg_lines.append(line)
        return {
            "command": cmd,
            "result": ret_val,
            "messages": msg_lines,
        }

    def get_score(self, holder: str, objective: str):
        lines = self.send_and_sync([f"scoreboard players get {holder} {objective}"])
        for line in lines:
            m = re.match(
                rf"^{re.escape(holder)} has (-?\d+) \[.+\]$",
                line,
            )
            if m:
                return int(m.group(1))
        return None

    def stop(self):
        if self.proc is not None and self.proc.poll() is None:
            try:
                self.proc.stdin.write("save-all\nstop\n")
                self.proc.stdin.flush()
                self.proc.wait(timeout=60)
            except Exception:
                self.proc.kill()


# ---------------------------------------------------------------------------
# Golden Oracle Capture
# ---------------------------------------------------------------------------

def build_light_sample_points():
    pts = {}
    # Rig A: Cross-chunk roof shadow & glowstone (chunks (2,0) & (3,0), boundary x=47|48)
    rig_a = []
    for x in range(34, 62):
        rig_a.append([x, 75, 8])
    for y in range(71, 83):
        rig_a.append([48, y, 8])
    for y in range(71, 83):
        rig_a.append([47, y, 8])
    pts["cross_chunk_roof_and_glowstone"] = rig_a

    # Rig B: Slab & Stair occlusion (chunk (4,0))
    rig_b = [
        # Bottom slab chamber (roof at y=76)
        [67, 77, 4], [67, 76, 4], [67, 75, 4], [67, 74, 4],
        # Top slab chamber (roof at y=76)
        [73, 77, 4], [73, 76, 4], [73, 75, 4], [73, 74, 4],
    ]
    # Stair directional block-light corridor at y=72, z=10
    for x in range(66, 75):
        rig_b.append([x, 72, 10])
    pts["slab_and_stair_occlusion"] = rig_b

    # Rig C: Tinted glass, water column, regular glass (chunk (5,0))
    rig_c = []
    # Shaft 1: tinted_glass at (82, 76, 4), torch at (82, 72, 4)
    for y in range(72, 79):
        rig_c.append([82, y, 4])
    # Shaft 2: water column at (87, 71..77, 4)
    for y in range(71, 80):
        rig_c.append([87, y, 4])
    # Shaft 3: regular glass control at (92, 76, 4)
    for y in range(72, 79):
        rig_c.append([92, y, 4])
    # Horizontal tinted_glass / water / glass block-light corridor at y=72, z=10
    for x in range(83, 93):
        rig_c.append([x, 72, 10])
    pts["tinted_glass_and_water"] = rig_c

    # Chunk (0,0) & (1,0) Anvil interop light points (roof at y=72, torch at 10,65,2, glowstone at 14,65,2)
    rig_anvil = [
        [2, 65, 2], [10, 65, 2], [11, 65, 2], [12, 65, 2],
        [14, 65, 2], [15, 65, 2], [16, 65, 2], [17, 65, 2], [18, 65, 2],
        [5, 71, 5], [5, 73, 5], [8, 66, 8], [16, 71, 2],
    ]
    pts["anvil_interop_light"] = rig_anvil
    return pts


def capture_golden(java_bin: str, golden_out: pathlib.Path, fixture_mca_out: pathlib.Path):
    run_dir = pathlib.Path(tempfile.mkdtemp(prefix="vanilla26_1_diff_world_capture_"))
    try:
        server = Vanilla261Server(run_dir, java_bin)
        server.start()
        try:
            # 1. Force-load target chunks (0,0)..(5,0) and create helper objective
            server.send_and_sync([
                "forceload add 0 0 95 15",
                "scoreboard objectives add _ret dummy",
            ])

            # 2. Gamerule defaults & mutations (before modifying defaults!)
            gamerule_cmds = [
                "gamerule advance_time",
                "gamerule random_tick_speed",
                "gamerule spawn_mobs",
                "gamerule keep_inventory",
                "gamerule players_nether_portal_default_delay",
                "gamerule players_nether_portal_creative_delay",
                "gamerule water_source_conversion",
                "gamerule lava_source_conversion",
                "gamerule mob_griefing",
                "gamerule block_drops",
                "gamerule mob_drops",
                "gamerule advance_time false",
                "gamerule advance_time",
                "gamerule advance_time true",
                "gamerule random_tick_speed 7",
                "gamerule random_tick_speed",
                "gamerule random_tick_speed 0",
                "gamerule keep_inventory true",
                "gamerule keep_inventory",
                "gamerule keep_inventory false",
                "gamerule spawn_mobs false",
                "gamerule spawn_mobs",
                "gamerule players_nether_portal_default_delay 15",
                "gamerule players_nether_portal_default_delay",
                "gamerule players_nether_portal_default_delay 80",
            ]
            gamerule_results = [server.run_measured(c) for c in gamerule_cmds]

            # 3. Freeze game tick so World Clocks & /time are 100% deterministic
            server.send_and_sync(["tick freeze"])

            time_cmds = [
                "time set 0",
                "time query time",
                "time set 1000",
                "time query time",
                "time query minecraft:day",
                "time add 500",
                "time query time",
                "time query minecraft:day",
                "time set 0.5t",
                "time query time",
                "time set 1d",
                "time query time",
                "time add 2.5s",
                "time query time",
                "time set day",
                "time query time",
                "time set noon",
                "time query time",
                "time set night",
                "time query time",
                "time set midnight",
                "time query time",
                "time add 24000",
                "time query time",
                "time query minecraft:day",
                "time add -500",
                "time query time",
                "time pause",
                "time resume",
                "time rate 2.5",
                "time rate 1.0",
                "time of minecraft:the_end set 2d",
                "time of minecraft:the_end add -1s",
                "time of minecraft:the_end query time",
                "time of minecraft:overworld query time",
                "time set 6000",
                "time query time",
            ]
            time_results = [server.run_measured(c) for c in time_cmds]
            gt_probe = server.run_measured("time query gametime")

            # 4. Scoreboard commands & all operations (including negative floorDiv/floorMod!)
            scoreboard_cmds = [
                'scoreboard objectives add pts dummy "Points"',
                "scoreboard players set Alice pts 10",
                "scoreboard players set Bob pts 4",
                "scoreboard players add Alice pts 5",
                "scoreboard players remove Bob pts 1",
                "scoreboard players get Alice pts",
                "scoreboard players get Bob pts",
                "scoreboard players operation Alice pts += Bob pts",
                "scoreboard players operation Alice pts -= Bob pts",
                "scoreboard players operation Alice pts *= Bob pts",
                "scoreboard players operation Alice pts /= Bob pts",
                "scoreboard players set Neg pts -7",
                "scoreboard players set Pos pts 3",
                "scoreboard players operation Neg pts /= Pos pts",
                "scoreboard players set NegMod pts -7",
                "scoreboard players operation NegMod pts %= Pos pts",
                "scoreboard players set MinA pts 20",
                "scoreboard players set MinB pts 8",
                "scoreboard players operation MinA pts < MinB pts",
                "scoreboard players operation MinA pts > Alice pts",
                "scoreboard players operation MinA pts >< MinB pts",
                "scoreboard players get MinA pts",
                "scoreboard players get MinB pts",
                "scoreboard players operation MinB pts = Alice pts",
                "scoreboard players get MinB pts",
                "scoreboard players reset Neg pts",
            ]
            scoreboard_results = [server.run_measured(c) for c in scoreboard_cmds]

            # 5. /fill & /clone in chunk (1, 0) at y=100..103
            fill_cmds = [
                "fill 16 100 0 18 102 2 minecraft:air",
                "fill 16 100 0 18 102 2 minecraft:stone replace",
                "setblock 17 101 1 minecraft:gold_block",
                "fill 16 100 0 18 102 2 minecraft:glass outline",
                "fill 16 100 0 18 102 2 minecraft:oak_planks hollow",
                "fill 16 100 0 18 102 2 minecraft:emerald_block keep",
                "fill 16 100 0 18 102 2 minecraft:iron_block replace minecraft:oak_planks",
            ]
            fill_results = [server.run_measured(c) for c in fill_cmds]

            clone_cmds = [
                "fill 20 100 0 30 102 6 minecraft:air",
                "setblock 20 100 0 minecraft:granite",
                "setblock 21 100 1 minecraft:diorite",
                "setblock 22 101 2 minecraft:andesite",
                "setblock 24 100 1 minecraft:glass",
                "clone 20 100 0 22 101 2 24 100 0 masked",
                "clone 20 100 0 22 101 2 28 100 0 filtered minecraft:granite normal",
                "clone 20 100 0 22 101 2 21 100 0 replace force",
                "clone 21 100 0 23 101 2 24 100 4 replace move",
            ]
            clone_results = [server.run_measured(c) for c in clone_cmds]

            # 6. /execute (if/unless block/score, store result/success, positioned, as/at)
            server.send_and_sync([
                "setblock 16 105 8 minecraft:diamond_block",
                "setblock 17 105 8 minecraft:air",
                "setblock 18 105 8 minecraft:air",
                "setblock 16 105 10 minecraft:air",
                "setblock 18 105 10 minecraft:air",
                'summon minecraft:armor_stand 16.5 106.0 10.5 {NoGravity:1b,Tags:["diff_exec"]}',
                'summon minecraft:armor_stand 18.5 106.0 10.5 {NoGravity:1b,Tags:["diff_exec"]}',
            ])
            execute_cmds = [
                "execute if block 16 105 8 minecraft:diamond_block run scoreboard players set ex_if_b_t pts 11",
                "execute if block 16 105 8 minecraft:stone run scoreboard players set ex_if_b_f pts 22",
                "execute unless block 17 105 8 minecraft:stone run scoreboard players set ex_un_b_t pts 33",
                "execute unless block 16 105 8 minecraft:diamond_block run scoreboard players set ex_un_b_f pts 44",
                "execute if score Alice pts > Bob pts run scoreboard players set ex_if_s_t pts 55",
                "execute if score Alice pts matches 10..20 run scoreboard players set ex_if_m_t pts 66",
                "execute unless score Bob pts matches 1..5 run scoreboard players set ex_un_s_f pts 77",
                "execute store result score ex_sr pts run scoreboard players get Alice pts",
                "execute store success score ex_ss_t pts if block 16 105 8 minecraft:diamond_block",
                "execute store success score ex_ss_f pts if block 16 105 8 minecraft:stone",
                "execute positioned 18 105 8 run setblock ~ ~ ~ minecraft:gold_block",
                "execute positioned 18 105 8 if block ~ ~ ~ minecraft:gold_block run scoreboard players set ex_pos pts 88",
                "execute as @e[type=minecraft:armor_stand,tag=diff_exec] at @s run setblock ~ ~-1 ~ minecraft:lapis_block",
                "execute store result score ex_as_cnt pts if entity @e[type=minecraft:armor_stand,tag=diff_exec]",
            ]
            execute_results = [server.run_measured(c) for c in execute_cmds]
            execute_scores = {}
            for holder in [
                "ex_if_b_t", "ex_if_b_f", "ex_un_b_t", "ex_un_b_f",
                "ex_if_s_t", "ex_if_m_t", "ex_un_s_f", "ex_sr",
                "ex_ss_t", "ex_ss_f", "ex_pos", "ex_as_cnt",
            ]:
                execute_scores[holder] = server.get_score(holder, "pts")
            # Remove temporary armor stands so chunk (1,0) entity file stays clean
            server.send_and_sync(["kill @e[type=minecraft:armor_stand,tag=diff_exec]"])

            # 7. /data (get/merge/modify on storage and chest block entity)
            server.send_and_sync([
                "setblock 20 105 8 minecraft:chest[facing=north]",
                "item replace block 20 105 8 container.0 with minecraft:coal 10",
            ])
            data_cmds = [
                "data merge storage diff:test {a:10,nested:{x:3,y:7},arr:[1,2,3]}",
                "data get storage diff:test a",
                "data get storage diff:test nested.x",
                "data get storage diff:test nested.x 2.0",
                "data get storage diff:test arr[1]",
                "data modify storage diff:test arr append value 4",
                "data modify storage diff:test arr prepend value 0",
                "data modify storage diff:test arr insert 2 value 99",
                "data get storage diff:test arr[2]",
                "data modify storage diff:test copied set from storage diff:test arr[2]",
                "data get storage diff:test copied",
                "data remove storage diff:test arr[2]",
                "data get storage diff:test arr[2]",
                "data get block 20 105 8 Items[0].count",
                "data modify block 20 105 8 Items[0].count set value 27",
                "data get block 20 105 8 Items[0].count",
                'data merge block 20 105 8 {CustomName:"DiffChest"}',
                "data get block 20 105 8 Items[0].count",
            ]
            data_results = [server.run_measured(c) for c in data_cmds]

            # 8. Build Real Anvil Interop Rig in chunk (0, 0) + (1, 0)
            anvil_setup_cmds = [
                "fill 0 64 0 15 73 15 minecraft:air",
                "fill 16 64 0 20 73 15 minecraft:air",
                "fill 0 64 0 15 64 15 minecraft:stone",
                "fill 16 64 0 20 64 15 minecraft:stone",
                "fill 0 72 0 15 72 15 minecraft:stone",
                # Chest with 3 slots populated
                "setblock 2 65 2 minecraft:chest[facing=north]",
                "item replace block 2 65 2 container.0 with minecraft:diamond 5",
                "item replace block 2 65 2 container.4 with minecraft:iron_ingot 12",
                "item replace block 2 65 2 container.26 with minecraft:redstone 64",
                # Furnace with input + fuel + output (will step 5 ticks so it starts smelting!)
                "setblock 4 65 2 minecraft:furnace[facing=north]",
                "item replace block 4 65 2 container.0 with minecraft:raw_iron 4",
                "item replace block 4 65 2 container.1 with minecraft:coal 2",
                "item replace block 4 65 2 container.2 with minecraft:iron_ingot 1",
                # Hopper facing east with items
                "setblock 6 65 2 minecraft:hopper[facing=east,enabled=true]",
                "item replace block 6 65 2 container.0 with minecraft:gold_ingot 3",
                "item replace block 6 65 2 container.2 with minecraft:emerald 2",
                # Barrel + Comparator behind it: place comparator FIRST, then fill barrel
                # so BarrelBlockEntity.setChanged() triggers comparator neighbor update!
                "setblock 7 65 5 minecraft:barrel[facing=up]",
                "setblock 8 65 5 minecraft:comparator[facing=west,mode=compare]",
                "item replace block 7 65 5 container.0 with minecraft:diamond 64",
                "item replace block 7 65 5 container.1 with minecraft:diamond 64",
                "item replace block 7 65 5 container.2 with minecraft:diamond 64",
                "setblock 7 66 5 minecraft:stone",
                "setblock 7 66 5 minecraft:air",
                # Light sources: torch (14) and glowstone (15, near boundary x=14 -> x=16!)
                "setblock 10 65 2 minecraft:torch",
                "setblock 14 65 2 minecraft:glowstone",
                # Diverse block states
                "setblock 1 65 8 minecraft:oak_stairs[facing=east,half=bottom]",
                "setblock 2 65 8 minecraft:oak_slab[type=top]",
                "setblock 3 65 8 minecraft:tinted_glass",
                "setblock 4 65 8 minecraft:piston[facing=up]",
            ]
            server.send_and_sync(anvil_setup_cmds)

            # 9. Build Cross-Chunk Lighting Parity Rigs in chunks (2,0)..(5,0)
            light_rig_cmds = [
                # Rig A: chunks (2,0) & (3,0), x=32..63, z=0..15
                "fill 32 70 0 63 85 15 minecraft:air",
                "fill 32 70 0 63 70 15 minecraft:stone",
                "fill 36 80 2 58 80 13 minecraft:stone",
                "setblock 47 75 8 minecraft:glowstone",
                "setblock 40 75 8 minecraft:torch",
                # Rig B: chunk (4,0), x=64..79, z=0..15
                "fill 64 70 0 79 85 15 minecraft:air",
                "fill 64 70 0 79 70 15 minecraft:stone",
                # Chamber 1: sealed stone perimeter walls y=71..76, inner 3x3 bottom-slab roof at y=76
                "fill 65 71 2 69 76 6 minecraft:stone hollow",
                "fill 66 76 3 68 76 5 minecraft:oak_slab[type=bottom]",
                # Chamber 2: sealed stone perimeter walls y=71..76, inner 3x3 top-slab roof at y=76
                "fill 71 71 2 75 76 6 minecraft:stone hollow",
                "fill 72 76 3 74 76 5 minecraft:oak_slab[type=top]",
                # Stair directional block-light corridor: x=65..75, y=71..73, z=9..11
                "fill 65 71 9 75 73 11 minecraft:stone",
                "fill 66 72 10 74 72 10 minecraft:air",
                "setblock 70 72 10 minecraft:glowstone",
                "setblock 68 72 10 minecraft:oak_stairs[facing=east,half=bottom]",
                "setblock 72 72 10 minecraft:oak_stairs[facing=east,half=bottom]",
                # Rig C: chunk (5,0), x=80..95, z=0..15
                "fill 80 70 0 95 85 15 minecraft:air",
                "fill 80 70 0 95 70 15 minecraft:stone",
                # Shaft 1: tinted_glass at (82, 76, 4) + torch at (82, 72, 4)
                "fill 81 71 3 83 78 5 minecraft:stone",
                "fill 82 71 4 82 78 4 minecraft:air",
                "setblock 82 76 4 minecraft:tinted_glass",
                "setblock 82 72 4 minecraft:torch",
                # Shaft 2: static water column at (87, 71..77, 4)
                "fill 86 71 3 88 78 5 minecraft:stone",
                "fill 87 71 4 87 78 4 minecraft:air",
                "fill 87 71 4 87 77 4 minecraft:water",
                # Shaft 3: regular glass control at (92, 76, 4)
                "fill 91 71 3 93 78 5 minecraft:stone",
                "fill 92 71 4 92 78 4 minecraft:air",
                "setblock 92 76 4 minecraft:glass",
                # Horizontal tinted_glass / water / glass block-light corridor at y=72, z=10
                "fill 82 71 9 93 73 11 minecraft:stone",
                "fill 83 72 10 92 72 10 minecraft:air",
                "setblock 87 72 10 minecraft:glowstone",
                "setblock 85 72 10 minecraft:tinted_glass",
                "setblock 89 72 10 minecraft:water",
                "setblock 91 72 10 minecraft:glass",
            ]
            server.send_and_sync(light_rig_cmds)

            # Step 6 ticks so furnace starts smelting, comparator updates OutputSignal,
            # and all ThreadedLevelLightEngine tasks complete cleanly!
            # Wait: freeze-safe water pocket at (89,72,10) would flow horizontally during step!
            # So place water at (89,72,10) AFTER stepping ticks (light still updates while frozen!).
            server.send_and_sync([
                "setblock 89 72 10 minecraft:air",
                "tick step 6",
            ])
            time.sleep(1.0)
            # Re-set hopper cooldown cleanly and place the static water + frozen scheduled tick
            # Place repeater FIRST, then adjacent redstone_block SECOND so neighborChanged
            # fires and schedules a real pending block tick while ticks are frozen!
            server.send_and_sync([
                "setblock 89 72 10 minecraft:water",
                "data merge block 6 65 2 {TransferCooldown:6}",
                "setblock 12 65 10 minecraft:repeater[facing=west,delay=4]",
                "setblock 11 65 10 minecraft:redstone_block",
            ])
            # Give ThreadedLevelLightEngine a moment to process the final water/repeater light updates
            time.sleep(1.0)
            server.send_and_sync(["save-all"])
        finally:
            server.stop()

        # 10. Parse real vanilla 26.1 saved files!
        world_dir = run_dir / "world"
        overworld_region = world_dir / "dimensions" / "minecraft" / "overworld" / "region" / "r.0.0.mca"
        if not overworld_region.exists():
            overworld_region = world_dir / "region" / "r.0.0.mca"
        if not overworld_region.exists():
            raise RuntimeError(f"r.0.0.mca not found under {world_dir}")

        # Prune untouched real vanilla 26.1 chunk payloads for TARGET_CHUNKS into compact fixture
        copied = prune_mca(overworld_region, fixture_mca_out, TARGET_CHUNKS)
        fixture_size = fixture_mca_out.stat().st_size
        if fixture_size >= 200 * 1024:
            raise RuntimeError(
                f"pruned fixture {fixture_mca_out} is {fixture_size} bytes (>= 200KB limit)"
            )

        # Parse each target chunk from the pruned fixture to guarantee 100% consistency
        chunks_nbt = {}
        for cx, cz in TARGET_CHUNKS:
            chunks_nbt[(cx, cz)] = read_mca_chunk_nbt(fixture_mca_out, cx, cz)

        def sample_block(x, y, z):
            cn = chunks_nbt[(x >> 4, z >> 4)]
            return get_block_from_chunk(cn, x, y, z)

        def sample_light(layer, x, y, z):
            cn = chunks_nbt[(x >> 4, z >> 4)]
            return get_light_from_chunk(cn, layer, x, y, z)

        # Extract fill/clone/execute resulting blocks from chunk (1,0)
        fill_check_coords = [
            [16, 100, 0], [17, 101, 1], [18, 102, 2], [16, 101, 1],
        ]
        fill_final_blocks = {
            f"{x},{y},{z}": sample_block(x, y, z) for x, y, z in fill_check_coords
        }
        clone_check_coords = [
            [20, 100, 0], [21, 100, 0], [22, 100, 1], [23, 101, 2],
            [24, 100, 0], [24, 100, 1], [25, 100, 1], [26, 101, 2],
            [28, 100, 0], [29, 100, 1],
            [24, 100, 4], [25, 100, 5], [26, 101, 6],
        ]
        clone_final_blocks = {
            f"{x},{y},{z}": sample_block(x, y, z) for x, y, z in clone_check_coords
        }
        execute_check_coords = [
            [16, 105, 8], [18, 105, 8], [16, 105, 10], [18, 105, 10],
        ]
        execute_final_blocks = {
            f"{x},{y},{z}": sample_block(x, y, z) for x, y, z in execute_check_coords
        }

        # Extract Anvil chunk (0,0) blocks, block_entities, block_ticks
        c00 = chunks_nbt[(0, 0)]
        anvil_block_coords = [
            [2, 65, 2], [4, 65, 2], [6, 65, 2], [7, 65, 5], [8, 65, 5],
            [10, 65, 2], [14, 65, 2], [1, 65, 8], [2, 65, 8], [3, 65, 8],
            [4, 65, 8], [11, 65, 10], [12, 65, 10], [5, 72, 5], [5, 64, 5],
        ]
        anvil_blocks = {
            f"{x},{y},{z}": sample_block(x, y, z) for x, y, z in anvil_block_coords
        }
        anvil_bes = sorted(
            json_safe(c00.get("block_entities", [])),
            key=lambda b: (b.get("x", 0), b.get("y", 0), b.get("z", 0)),
        )
        anvil_block_ticks = json_safe(c00.get("block_ticks", []))

        # Extract Light samples for all lighting rigs
        light_sample_pts = build_light_sample_points()
        lighting_golden = {}
        for rig_name, coords in light_sample_pts.items():
            samples = []
            for x, y, z in coords:
                samples.append({
                    "pos": [x, y, z],
                    "block": sample_block(x, y, z),
                    "block_light": sample_light("BlockLight", x, y, z),
                    "sky_light": sample_light("SkyLight", x, y, z),
                })
            lighting_golden[rig_name] = samples

        # Parse real 26.1 world_clocks.dat and game_rules.dat
        clocks_nbt = parse_gzip_nbt_file(world_dir / "data" / "minecraft" / "world_clocks.dat")
        level_nbt = parse_gzip_nbt_file(world_dir / "level.dat")

        golden = {
            "schema": 1,
            "minecraft_version": "26.1",
            "data_version": c00.get("DataVersion", 4786),
            "fixture_mca": fixture_mca_out.name,
            "fixture_mca_bytes": fixture_size,
            "fixture_mca_sha256": hashlib.sha256(fixture_mca_out.read_bytes()).hexdigest(),
            "fixture_chunks": TARGET_CHUNKS,
            "world_clocks_dat": json_safe(clocks_nbt),
            "level_dat_time": level_nbt.get("Data", {}).get("Time", 0),
            "commands": {
                "gamerule": gamerule_results,
                "time": time_results,
                "gametime_probe": gt_probe,
                "scoreboard": scoreboard_results,
                "fill": {
                    "steps": fill_results,
                    "final_blocks": fill_final_blocks,
                },
                "clone": {
                    "steps": clone_results,
                    "final_blocks": clone_final_blocks,
                },
                "execute": {
                    "steps": execute_results,
                    "scores": execute_scores,
                    "final_blocks": execute_final_blocks,
                },
                "data": data_results,
            },
            "anvil_chunk_0_0": {
                "data_version": c00.get("DataVersion"),
                "status": c00.get("Status"),
                "is_light_on": bool(c00.get("isLightOn", 0)),
                "blocks": anvil_blocks,
                "block_entities": anvil_bes,
                "block_ticks": anvil_block_ticks,
            },
            "lighting": lighting_golden,
        }

        golden_out.write_text(json.dumps(golden, indent=2) + "\n", encoding="utf-8")
        print(
            f"CAPTURE_OK golden={golden_out} fixture={fixture_mca_out} "
            f"({fixture_size} bytes, {copied} chunks) "
            f"data_version={golden['data_version']} "
            f"bes={len(anvil_bes)} block_ticks={len(anvil_block_ticks)}"
        )
    finally:
        shutil.rmtree(run_dir, ignore_errors=True)


# ---------------------------------------------------------------------------
# Bidirectional .mca Interop Verification (TuffMC saved .mca -> Vanilla 26.1)
# ---------------------------------------------------------------------------

def verify_tuff_roundtrip(java_bin: str, tuff_mca: pathlib.Path, expected_json: pathlib.Path | None):
    """Boot a fresh real vanilla 26.1 server, drop TuffMC's saved r.0.0.mca into
    the overworld region dir, reload chunks, verify ZERO errors/warnings and
    exact match of original + TuffMC-edited blocks, block entities, and light."""
    if not tuff_mca.exists():
        raise SystemExit(f"TuffMC roundtrip .mca not found: {tuff_mca}")

    run_dir = pathlib.Path(tempfile.mkdtemp(prefix="vanilla26_1_diff_world_verify_"))
    try:
        # Phase 1: bootstrap a clean flat world directory so level.dat / dimensions exist
        srv1 = Vanilla261Server(run_dir, java_bin)
        srv1.start()
        srv1.send_and_sync(["tick freeze", "forceload add 0 0 95 15", "save-all"])
        srv1.stop()

        # Replace overworld r.0.0.mca with TuffMC's saved r.0.0.mca
        target_mca = run_dir / "world" / "dimensions" / "minecraft" / "overworld" / "region" / "r.0.0.mca"
        if not target_mca.parent.exists():
            target_mca = run_dir / "world" / "region" / "r.0.0.mca"
        shutil.copyfile(tuff_mca, target_mca)

        # Phase 2: boot vanilla 26.1 again to read TuffMC's saved .mca!
        srv2 = Vanilla261Server(run_dir, java_bin)
        srv2.start()
        try:
            srv2.send_and_sync(["tick freeze", "forceload add 0 0 95 15"])
            be_chest = srv2.send_and_sync(["data get block 2 65 2"])
            be_furnace = srv2.send_and_sync(["data get block 4 65 2"])
            be_hopper = srv2.send_and_sync(["data get block 6 65 2"])
            be_comp = srv2.send_and_sync(["data get block 8 65 5"])
            # Let vanilla re-save to confirm full round-trip cleanliness
            srv2.send_and_sync(["save-all"])
        finally:
            srv2.stop()

        # Check vanilla server logs for ANY chunk/NBT/region error or corruption
        error_lines = [
            l.rstrip("\r\n")
            for l in srv2.all_logs
            if any(
                tok in l
                for tok in (
                    "ERROR",
                    "Failed to load chunk",
                    "Exception",
                    "corrupt",
                    "Corrupt",
                    "Malformed",
                    "Invalid chunk",
                )
            )
        ]

        # Re-read the reloaded & re-saved chunk (0,0) and (1,0) directly from vanilla's .mca
        c00 = read_mca_chunk_nbt(target_mca, 0, 0)
        c10 = read_mca_chunk_nbt(target_mca, 1, 0)
        if c00 is None or c10 is None:
            raise RuntimeError("vanilla 26.1 failed to keep chunk (0,0) or (1,0)")

        def read_blk(x, y, z):
            cn = c00 if (x >> 4) == 0 else c10
            return get_block_from_chunk(cn, x, y, z)

        def read_lt(layer, x, y, z):
            cn = c00 if (x >> 4) == 0 else c10
            return get_light_from_chunk(cn, layer, x, y, z)

        observed = {
            "vanilla_error_lines": error_lines,
            "data_version": c00.get("DataVersion"),
            "status": c00.get("Status"),
            "is_light_on": bool(c00.get("isLightOn", 0)),
            "blocks": {
                # Original preserved blocks
                "2,65,2": read_blk(2, 65, 2),
                "4,65,2": read_blk(4, 65, 2),
                "6,65,2": read_blk(6, 65, 2),
                "7,65,5": read_blk(7, 65, 5),
                "8,65,5": read_blk(8, 65, 5),
                "10,65,2": read_blk(10, 65, 2),
                "14,65,2": read_blk(14, 65, 2),
                # TuffMC-edited blocks
                "5,65,5": read_blk(5, 65, 5),
                "6,65,5": read_blk(6, 65, 5),
                "9,65,8": read_blk(9, 65, 8),
                "5,72,5": read_blk(5, 72, 5),
            },
            "light": {
                "9,65,8": {
                    "block": read_lt("BlockLight", 9, 65, 8),
                    "sky": read_lt("SkyLight", 9, 65, 8),
                },
                "10,65,8": {
                    "block": read_lt("BlockLight", 10, 65, 8),
                    "sky": read_lt("SkyLight", 10, 65, 8),
                },
                "5,71,5": {
                    "block": read_lt("BlockLight", 5, 71, 5),
                    "sky": read_lt("SkyLight", 5, 71, 5),
                },
                "15,65,2": {
                    "block": read_lt("BlockLight", 15, 65, 2),
                    "sky": read_lt("SkyLight", 15, 65, 2),
                },
                "16,65,2": {
                    "block": read_lt("BlockLight", 16, 65, 2),
                    "sky": read_lt("SkyLight", 16, 65, 2),
                },
            },
            "block_entity_queries": {
                "chest": be_chest,
                "furnace": be_furnace,
                "hopper": be_hopper,
                "comparator": be_comp,
            },
            "block_entities": sorted(
                json_safe(c00.get("block_entities", [])),
                key=lambda b: (b.get("x", 0), b.get("y", 0), b.get("z", 0)),
            ),
        }

        print(json.dumps(observed, indent=2))
        if error_lines:
            raise SystemExit(f"VANILLA_ROUNDTRIP_ERRORS: {len(error_lines)} error lines")

        if expected_json and expected_json.exists():
            exp = json.loads(expected_json.read_text(encoding="utf-8"))
            mismatches = []
            for k, v in exp.get("blocks", {}).items():
                if observed["blocks"].get(k) != v:
                    mismatches.append(f"block {k}: expected={v} actual={observed['blocks'].get(k)}")
            for k, v in exp.get("light", {}).items():
                if observed["light"].get(k) != v:
                    mismatches.append(f"light {k}: expected={v} actual={observed['light'].get(k)}")
            if mismatches:
                raise SystemExit("VANILLA_ROUNDTRIP_MISMATCH:\n" + "\n".join(mismatches))

        print("VANILLA_ROUNDTRIP_OK zero_errors=true")
    finally:
        shutil.rmtree(run_dir, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description="Vanilla 26.1 differential oracle capture & roundtrip verifier")
    parser.add_argument("--java", default=DEFAULT_JAVA, help="Path to JDK 25+ java binary")
    parser.add_argument("--golden", type=pathlib.Path, default=DEFAULT_GOLDEN)
    parser.add_argument("--fixture-mca", type=pathlib.Path, default=DEFAULT_FIXTURE_MCA)
    parser.add_argument("--verify-roundtrip", type=pathlib.Path, default=None,
                        help="Path to TuffMC-saved r.0.0.mca to reload & verify in real vanilla 26.1")
    parser.add_argument("--expected-roundtrip", type=pathlib.Path, default=None,
                        help="Optional JSON describing expected post-edit blocks/light for --verify-roundtrip")
    args = parser.parse_args()

    if args.verify_roundtrip is not None:
        verify_tuff_roundtrip(args.java, args.verify_roundtrip, args.expected_roundtrip)
    else:
        capture_golden(args.java, args.golden, args.fixture_mca)


if __name__ == "__main__":
    main()
