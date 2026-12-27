"""Build the TickLab E6 datapack in a new directory (Python 3.9+)."""
import json
import sys
from pathlib import Path

COUNT = 2048
STACK = 63
POS = "8.5 64 8.5"
WARMUP = 160
TICKS = 640


def functions():
    yield "setup", [
        "setblock 8 63 8 minecraft:stone",
        "execute if loaded 8 64 8 if block 8 63 8 minecraft:stone run say READY_E6",
        "say SETUP_E6",
    ]
    yield "spawn", [
        f'summon minecraft:item {POS} '
        f'{{Item:{{id:"minecraft:stone",count:{STACK}}},Motion:[0.0d,0.0d,0.0d]}}'
    ] * COUNT + ["say SPAWNED_E6"]
    yield "check", [
        "scoreboard players set total tl 0",
        "scoreboard players set here tl 0",
        "scoreboard players set valid tl 0",
        "execute store result score total tl run execute if entity @e",
        f"execute positioned {POS} store result score here tl run execute if entity "
        "@e[type=minecraft:item,distance=..0.001]",
        "execute store result score valid tl run execute if entity "
        f'@e[type=minecraft:item,nbt={{Item:{{id:"minecraft:stone",count:{STACK}}}}}]',
        *[f"execute if score {k} tl matches {COUNT} run say PASS_E6_{k}"
          for k in ("total", "here", "valid")],
        "say CHECKED_E6",
    ]
    yield "arm", [
        f"schedule function tl:e6_start {WARMUP}t append",
        f"schedule function tl:e6_end {WARMUP + TICKS}t append",
        f"schedule function tl:e6_drain {WARMUP + TICKS + 21}t append",
        "say ARMED_E6",
    ]
    yield "start", ["say START_E6"]
    yield "end", ["say END_E6"]
    yield "drain", ["say DRAIN_E6"]
    yield "clean", ["kill @e[type=minecraft:item]", "say CLEAN_E6"]


def generate(root):
    target = root / "data/tl/function"
    target.mkdir(parents=True, exist_ok=False)
    pack = dict(pack_format=101, min_format=101, max_format=150, description="TickLab E6")
    (root / "pack.mcmeta").write_text(json.dumps({"pack": pack}), encoding="utf-8")
    for name, commands in functions():
        (target / f"e6_{name}.mcfunction").write_bytes(("\n".join(commands) + "\n").encode())


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
