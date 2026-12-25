"""Write the measured F8 data pack into a new directory. See f8.md for the world setup."""

import argparse
import hashlib
import json
from pathlib import Path

DIGEST = "20080bd7fe0be1abed94464d4583473936270deec1fdfe9b729d9ad9a572b4f2"
NETHER = "execute in minecraft:the_nether run "
AREA = "x=0,y=-64,z=0,dx=230,dy=360,dz=160"
PIG = f"@e[type=zombified_piglin,{AREA}]"


def functions():
    build, check, schedule, stats, watch = [], [], [], [], ["say CHK"]
    # First damage tick for each portal, bottom to top. Spawns lead by two ticks.
    for i, first in enumerate([90, 87, 89, 86, 88, 85]):
        y = 76 + 7 * i
        build.extend([
            NETHER + f"fill 18 {y-1} 10 22 {y+3} 10 obsidian",
            NETHER + f"fill 19 {y} 10 21 {y+2} 10 air",
            NETHER + f"setblock 20 {y} 10 fire",
        ])
        check.append(NETHER + f"execute if block 20 {y} 10 nether_portal run say NG{i}")
        yield f"sp{i}", [
            NETHER + f'summon minecraft:zombified_piglin {19.5+j%3} {y}.05 10.52 '
            f'{{IsBaby:0b,Tags:["p{i}"],Motion:[0.0d,0.0d,0.0d]}}'
            for j in range(180)
        ]
        exit_box = f"@e[type=zombified_piglin,x=159,y={y},z=78,dx=2,dy=2,dz=2]"
        gate = f"execute if block 160 {y} 79 nether_portal run "
        yield f"hit{i}", [
            gate + "scoreboard players add gates tl 1",
            "scoreboard players set got tl 0",
            f"execute store result score got tl run execute if entity {PIG}",
            f"scoreboard players operation hits{i} tl += got tl",
            "execute unless score got tl matches 180 run scoreboard players add bad tl 1",
            f"execute unless entity {exit_box} run scoreboard players add empty tl 1",
            f"execute if entity @e[type=zombified_piglin,{AREA},tag=!p{i}] run scoreboard players add wrong tl 1",
            f"execute as {PIG} run damage @s 100 minecraft:player_attack by Gold0",
        ]
        for tick in range(first, first + 720, 6):
            schedule.append(f"schedule function tl:sp{i} {tick-2}t append")
            schedule.append(f"schedule function tl:hit{i} {tick}t append")
        # Preserve the original diagnostic functions, which are not scheduled by arm.
        yield f"clean{i}", [f"fill 159 {y} 79 161 {y+2} 79 air replace sculk_vein"]
        watch.extend([
            gate + f"say G{i}",
            f"execute if entity {PIG} run say P{i}",
            f"execute if entity @e[type=item,x=159,y={y},z=78,dx=2,dy=2,dz=2] run say I{i}",
            f"execute if entity @e[type=item,x=158,y={y},z=68,dx=4,dy=3,dz=7] run say CH{i}",
        ])
        stats.append(f"execute if entity @e[type=zombified_piglin,tag=p{i},distance=..500] run say LIVE{i}")

    for prefix, dim in [("N", "the_nether"), ("O", "overworld")]:
        for kind in ("zombified_piglin", "item", "experience_orb", "hopper_minecart"):
            stats.append(f"scoreboard players set {prefix}{kind} tl 0")
            stats.append(f"execute in minecraft:{dim} run execute store result score {prefix}{kind} tl "
                         f"run execute if entity @e[type={kind},x=-200,y=-64,z=-200,dx=600,dy=380,dz=600]")
    for name, x, y, z, dx, dy, dz in [
        ("near", 158, 72, 77, 5, 48, 4), ("ice", 158, 72, 68, 5, 48, 8), ("later", 0, 62, 0, 157, 78, 98)
    ]:
        stats.append(f"scoreboard players set {name} tl 0")
        stats.append(f"execute store result score {name} tl run execute if entity "
                     f"@e[type=item,x={x},y={y},z={z},dx={dx},dy={dy},dz={dz}]")
    alarm = "execute if block 17 111 55 redstone_lamp[lit=true] run "
    yield "stat", stats + [alarm + "say ALARM", "say STAT"]
    yield "loaded", [
        f"execute if loaded {16*x} 90 {16*z} run say LOADED_{x}_{z}" for x in range(11) for z in range(6)
    ] + [
        NETHER + f"execute if loaded {16*x} 90 {16*z} run say LOADED_N{x}_{z}"
        for x in range(3) for z in range(-1, 2)
    ] + ["say READYCHK"]
    yield "build", build + ["say BUILT"]
    yield "ck", check + ["say CHECK"]
    yield "watch", watch + ["schedule function tl:watch 1t"]
    yield "probe", ["say TLAB_START", "setblock 6 64 6 stone", "schedule function tl:finish 10t"]
    yield "finish", ["setblock 6 64 6 glass", "say TLAB_STOP"]
    yield "alert", [alarm + "scoreboard players add alarm_gt tl 1", "schedule function tl:alert 1t"]
    schedule.extend(["scoreboard players set alarm_gt tl 0", "schedule function tl:alert 1t"])
    for name, tick in [("begin", 203), ("end", 803)]:
        yield name, ["say " + name.upper()]
        schedule.append(f"schedule function tl:{name} {tick}t")
    for start in range(0, 600, 12):
        yield f"s{start}", [f"say STEP_{start}"]
        schedule.append(f"schedule function tl:s{start} {203+start}t append")
    counters = ["gates", "bad"] + [f"hits{i}" for i in range(6)]
    yield "arm", [f"scoreboard players set {k} tl 0" for k in counters] + schedule + ["say ARMED"]


def pack():
    meta = dict(pack_format=101, min_format=101, max_format=150, description="TickLab")
    files = {"pack.mcmeta": json.dumps({"pack": meta}).encode()}
    for name, commands in functions():
        files[f"data/tl/function/{name}.mcfunction"] = ("\n".join(commands) + "\n").encode()
    hashes = {k: hashlib.sha256(v).hexdigest() for k, v in files.items()}
    if hashlib.sha256(json.dumps(hashes, sort_keys=True).encode()).hexdigest() != DIGEST:
        raise ValueError("F8 data pack differs from the recorded input")
    return files


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("destination", type=Path)
    root = parser.parse_args().destination
    files = pack()
    root.mkdir(parents=True, exist_ok=False)
    for name, data in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
