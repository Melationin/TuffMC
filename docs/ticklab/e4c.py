"""Generate TickLab E4c in a new datapack directory for an isolated test world."""
import json
from pathlib import Path
import sys


def functions():
    # Same order as E4. The first four arrays carry empty chest minecarts.
    build = ["kill @e[type=!minecraft:player]", "setblock 95 40 63 air"]
    clean = [build[0]]
    hoppers = []
    for i in range(64):
        x = 4 + 16 * (i % 12)
        y = 63 + 64 * (i // 36)
        z = 4 + 64 * (i // 12 % 3)
        clean.append(f"fill {x-1} {y-2} {z-1} {x+1} {y+43} {z+46} air")
        for height in range(y, y + 48, 6):
            for row in range(z, z + 48, 3):
                build.extend([f"setblock {x} {height-1} {row} barrel",
                              f"setblock {x} {height} {row} hopper"])
                hoppers.append((x, height, row))

    carts = [(x + 0.5, y + 1, z + 0.5) for x, y, z in hoppers[:512]]
    assert len(set(hoppers)) == 8192 and len(set(carts)) == 512
    yield "build0", build[:12000] + ["say SEG_e4c_build0"]
    yield "build1", build[12000:] + [
        f"summon minecraft:chest_minecart {x} {y}.1 {z}" for x, y, z in carts
    ] + ["say BUILT_E4c"]
    # Run outside both ends of the measurement. Disjoint radii and the global
    # count together require exactly one chest minecart at each test position.
    yield "check", ["scoreboard players set aligned tl 0"] + [
        f"execute positioned {x} {y} {z} if entity @e[type=minecraft:chest_minecart,"
        "distance=..0.55,limit=1] run scoreboard players add aligned tl 1"
        for x, y, z in carts
    ] + [
        "scoreboard players set n tl 0",
        "execute store result score n tl run execute if entity @e",
        "execute if score aligned tl matches 512 if score n tl matches 512 run say ALIGNED_E4c_512",
        "say CHECKED_E4c",
    ]
    yield "arm", [
        "schedule function tl:e4c_0 160t append",
        "schedule function tl:e4c_1 800t append",
        "schedule function tl:e4c_2 821t append",
        "say ARMED_E4c",
    ]
    yield "0", ["say START_E4c"]
    yield "1", ["say END_E4c", "scoreboard players set ok tl 0"] + [
        f"execute if block {x} {y} {z} hopper[enabled=true] run scoreboard players add ok tl 1"
        for x, y, z in hoppers
    ] + [
        "execute if score ok tl matches 8192 run say PASS_E4c_enabled",
        "execute unless score ok tl matches 8192 run say FAIL_E4c_enabled",
    ]
    yield "2", ["say DRAIN_E4c"]
    yield "clean", clean + [build[0], "say CLEAN_E4c"]


def generate(root):
    target = root / "data/tl/function"
    target.mkdir(parents=True, exist_ok=False)
    pack = dict(pack_format=101, min_format=101, max_format=150, description="TickLab E4c")
    (root / "pack.mcmeta").write_text(json.dumps({"pack": pack}), encoding="utf-8")
    for name, commands in functions():
        (target / f"e4c_{name}.mcfunction").write_bytes(("\n".join(commands) + "\n").encode())


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
