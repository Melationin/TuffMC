#!/usr/bin/env python3
"""Unified Fabric 26.1 + Lithium (+ ECO) benchmark runner matching TuffMC benchmarks."""
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
RUNTIME = ROOT / "runtime"
CACHE = RUNTIME / "mods_cache"
BASE_RUN = RUNTIME / "bench_lithium"
MOD_JAR = ROOT / "mod" / "build" / "libs" / "modid-1.0.0.jar"
JDK_JAVA = RUNTIME / "jdk" / "bin" / "java"
SCRATCH_ROOT = Path("/tmp/fabric26_1_bench")

LITHIUM_JAR = CACHE / "lithium-fabric-0.24.7+mc26.1.2.jar"
FABRIC_API_JAR = CACHE / "fabric-api-0.155.3+26.1.2.jar"
ECO_JAR = CACHE / "entity_collision_optimizer-1.0.0-mc26.1-alpha.12.jar"


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def run_fabric_mode(
    name: str,
    mods: list[Path],
    jvm_props: list[str],
    *,
    level_seed: str = "20261",
    level_type: str = r"minecraft\:flat",
    generator_settings: str = r'{"layers"\:[{"block"\:"minecraft\:air","height"\:1}],"biome"\:"minecraft\:plains"}',
    difficulty: str = "normal",
    world_src: Path | None = None,
    extra_jvm_args: list[str] | None = None,
    timeout_s: int = 600,
) -> list[str]:
    run_dir = SCRATCH_ROOT / name
    if run_dir.exists():
        shutil.rmtree(run_dir)
    run_dir.mkdir(parents=True, exist_ok=True)

    # Reuse remapped jars / libraries / versions from bench_lithium for instant startup
    for shared in ("libraries", "versions", ".fabric"):
        src = BASE_RUN / shared
        if src.exists():
            os.symlink(src, run_dir / shared)
    shutil.copy2(CACHE / "fabric-server-26.1.jar", run_dir / "fabric-server-26.1.jar")

    mods_dir = run_dir / "mods"
    mods_dir.mkdir(parents=True, exist_ok=True)
    for jar in mods:
        if not jar.exists():
            raise FileNotFoundError(f"Missing mod jar: {jar}")
        shutil.copy2(jar, mods_dir / jar.name)

    if world_src is not None:
        shutil.copytree(world_src, run_dir / "world")

    port = free_port()
    (run_dir / "eula.txt").write_text("eula=true\n", encoding="utf-8")
    props = [
        "online-mode=false",
        f"level-seed={level_seed}",
        f"level-type={level_type}",
        f"difficulty={difficulty}",
        "spawn-protection=0",
        "view-distance=10",
        "simulation-distance=10",
        "max-tick-time=-1",
        "pause-when-empty-seconds=0",
        "enable-status=false",
        f"server-port={port}",
    ]
    if generator_settings:
        props.append(f"generator-settings={generator_settings}")
    (run_dir / "server.properties").write_text("\n".join(props) + "\n", encoding="utf-8")

    java_bin = str(JDK_JAVA) if JDK_JAVA.exists() else "java"
    cmd = [
        java_bin,
        "-Xms4G",
        "-Xmx8G",
        "-XX:+UseG1GC",
        "--enable-native-access=ALL-UNNAMED",
    ]
    if extra_jvm_args:
        cmd.extend(extra_jvm_args)
    cmd.extend(jvm_props)
    cmd.extend(["-jar", "fabric-server-26.1.jar", "nogui"])

    print(f"\n================ [{name}] ================", flush=True)
    t0 = time.monotonic()
    proc = subprocess.Popen(
        cmd,
        cwd=str(run_dir),
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )

    markers = (
        "CRAMMING_",
        "FLUID_BENCH",
        "BLOCKLIGHT_BENCH",
        "WORLDGEN_BENCH",
        "NATURALSPAWN_BENCH",
        "WORLD_EATER_",
        "RTBENCH_RESULT",
        "TUFFBENCH_ERROR",
    )
    done_markers = (
        "CRAMMING_DONE",
        "FLUID_BENCH",
        "BLOCKLIGHT_BENCH",
        "WORLDGEN_BENCH",
        "NATURALSPAWN_BENCH",
        "WORLD_EATER_BENCH",
        "RTBENCH_RESULT",
        "TUFFBENCH_ERROR",
    )
    captured: list[str] = []
    saw_done = False
    killed_after_done = False
    shutdown_timer = None

    def force_stop():
        nonlocal killed_after_done
        if proc.poll() is None:
            killed_after_done = True
            proc.terminate()

    timeout_timer = threading.Timer(timeout_s, force_stop)
    timeout_timer.daemon = True
    timeout_timer.start()

    assert proc.stdout is not None
    try:
        for line in proc.stdout:
            s = line.rstrip("\r\n")
            if any(m in s for m in markers):
                captured.append(s)
                print(f"[{name}] {s}", flush=True)
                if any(d in s for d in done_markers) and not saw_done:
                    saw_done = True
                    shutdown_timer = threading.Timer(6.0, force_stop)
                    shutdown_timer.daemon = True
                    shutdown_timer.start()
            elif any(
                k in s
                for k in (
                    "EntityCollisionOptimizer",
                    "entity_collision_optimizer",
                    "Lithium",
                    "lithium",
                    "Loaded ",
                    "ERROR",
                    "Exception",
                    "Caused by",
                    "Mixin",
                )
            ):
                if "WARN" not in s or "EntityCollision" in s or "Lithium" in s:
                    print(f"[{name}] {s}", flush=True)
    finally:
        timeout_timer.cancel()
        if shutdown_timer is not None:
            shutdown_timer.cancel()

    if killed_after_done:
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
        rc = 0 if saw_done else 1
    else:
        rc = proc.wait()

    elapsed = time.monotonic() - t0
    print(f"[{name}] done rc={rc} wall={elapsed:.1f}s", flush=True)
    if rc != 0 or not saw_done:
        raise RuntimeError(f"Benchmark [{name}] failed (rc={rc}, saw_done={saw_done})")
    return captured


def main():
    targets = sys.argv[1:] if len(sys.argv) > 1 else ["creeper_lithium", "creeper_lithium_eco"]
    for t in targets:
        if t == "creeper_lithium":
            run_fabric_mode(
                "creeper_lithium",
                [MOD_JAR, LITHIUM_JAR],
                ["-Dtuffbench.mode=creeper_cramming"],
                timeout_s=900,
            )
        elif t == "creeper_lithium_eco":
            run_fabric_mode(
                "creeper_lithium_eco",
                [MOD_JAR, LITHIUM_JAR, FABRIC_API_JAR, ECO_JAR],
                ["-Dtuffbench.mode=creeper_cramming"],
                timeout_s=900,
            )
        elif t == "fluid":
            run_fabric_mode(
                "fluid_lithium",
                [MOD_JAR, LITHIUM_JAR],
                ["-Dtuffbench.mode=fluid"],
            )
        elif t == "block_light":
            run_fabric_mode(
                "block_light_lithium",
                [MOD_JAR, LITHIUM_JAR],
                ["-Dtuffbench.mode=block_light"],
            )
        elif t == "worldgen":
            run_fabric_mode(
                "worldgen_lithium",
                [MOD_JAR, LITHIUM_JAR],
                ["-Dtuffbench.mode=worldgen", "-Dtuffbench.worldgenSize=32"],
                level_seed="849201745213",
                level_type=r"minecraft\:normal",
                generator_settings="",
                difficulty="normal",
                timeout_s=600,
            )
        elif t == "natural_spawn":
            run_fabric_mode(
                "natural_spawn_lithium",
                [MOD_JAR, LITHIUM_JAR],
                ["-Dtuffbench.mode=natural_spawn"],
            )
        elif t == "random_tick":
            run_fabric_mode(
                "random_tick_lithium",
                [MOD_JAR, LITHIUM_JAR],
                [
                    "-Drtbench.enabled=true",
                    "-Drtbench.stopEntities=true",
                    "-Drtbench.chunkCount=9000",
                    "-Drtbench.warmupTicks=100",
                    "-Drtbench.measureTicks=1000",
                    "-Drtbench.randomTickSpeed=3",
                ],
                level_seed="20261",
                level_type=r"minecraft\:normal",
                generator_settings="",
                difficulty="peaceful",
                world_src=RUNTIME / "world_master",
                timeout_s=600,
            )
        elif t == "world_eater":
            we_file = Path("/tmp/world_eater_blocks.tsv")
            if not we_file.exists():
                raise FileNotFoundError(f"Missing {we_file}; export litematic first")
            run_fabric_mode(
                "world_eater_lithium",
                [MOD_JAR, LITHIUM_JAR],
                [
                    "-Dtuffbench.mode=world_eater",
                    f"-Dtuffbench.worldEaterFile={we_file}",
                    "-Dtuffbench.worldEaterTicks=3000",
                ],
                level_type=r"minecraft\:flat",
                generator_settings=r'{"layers"\:[{"block"\:"minecraft\:air","height"\:1}],"biome"\:"minecraft\:the_void"}',
                difficulty="peaceful",
                timeout_s=900,
            )
        else:
            raise ValueError(f"Unknown target: {t}")


if __name__ == "__main__":
    main()
