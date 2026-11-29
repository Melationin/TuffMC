#!/usr/bin/env python3
"""Extract all Minecraft Java Edition 26.1 vanilla runtime/validation assets for TuffMC.

TuffMC does not redistribute Mojang's copyrighted vanilla assets. Run this script
with your own official Minecraft 26.1 dedicated server JAR (and optionally the
official 26.1 client JAR for `tuff_client` block textures):

    python3 scripts/extract_assets.py --server-jar /path/to/server.jar
    python3 scripts/extract_assets.py --server-jar /path/to/server.jar --client-jar /path/to/26.1.jar

Extracted directories (under `assets/` by default):
  - `loot26_1/`       Vanilla loot tables (`data/minecraft/loot_table/**.json`) + manifest
  - `recipe26_1/`     Vanilla recipes (`data/minecraft/recipe/**.json`)
  - `worldgen26_1/`   Vanilla worldgen JSONs, biome tags, and structure NBTs
  - `block26_1/`      Vanilla block tag sources + Java-probed block/state/tag metadata
  - `light26_1/`      Java-probed block light & occlusion face metadata
  - `protocol775/`    Java-probed protocol 775 registries, packet IDs, and configuration dump
  - `textures/block/` (Optional, requires `--client-jar`) Block PNGs for `tuff_client`
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

EXPECTED_BUNDLER_SHA1 = "3872a7f07a1a595e651aef8b058dfc2bb3772f46"
EXPECTED_INNER_SHA256 = "a7fed6f7d88379349e35ae0c6e9881d4484605132f6f620376a3868eea6cce52"
INNER_JAR_ENTRY = "META-INF/versions/26.1/server-26.1.jar"
MIN_JAVA_MAJOR = 25

WORLDGEN_CATEGORIES = (
    "biome/",
    "configured_carver/",
    "configured_feature/",
    "density_function/",
    "multi_noise_biome_source_parameter_list/",
    "noise/",
    "noise_settings/",
    "placed_feature/",
    "processor_list/",
    "structure/",
    "structure_set/",
    "template_pool/",
    "world_preset/",
)

CLIENT_TEXTURE_NAMES = [
    "bedrock", "slime_block", "honey_block_bottom", "honey_block_side",
    "honey_block_top", "smooth_stone", "sand", "stone_bricks",
    "redstone_lamp", "redstone_lamp_on", "white_terracotta",
    "dead_tube_coral_fan", "dead_brain_coral_fan", "dead_bubble_coral_fan",
    "dead_fire_coral_fan", "dead_horn_coral_fan", "cobblestone", "obsidian",
    "glass", "piston_bottom", "piston_inner", "piston_side", "piston_top",
    "piston_top_sticky", "observer_back", "observer_back_on", "observer_front",
    "observer_side", "observer_top", "note_block", "redstone_block",
    "tnt_bottom", "tnt_side", "tnt_top", "grass_block_top", "grass_block_side",
    "grass_block_side_overlay", "grass_block_snow", "dirt", "rail",
    "rail_corner", "powered_rail", "powered_rail_on", "detector_rail",
    "detector_rail_on", "activator_rail", "activator_rail_on",
] + [
    f"{color}_wool"
    for color in (
        "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink",
        "gray", "light_gray", "cyan", "purple", "blue", "brown", "green",
        "red", "black",
    )
]


def sha1_file(path: Path) -> str:
  h = hashlib.sha1()
  with path.open("rb") as f:
    for chunk in iter(lambda: f.read(1 << 20), b""):
      h.update(chunk)
  return h.hexdigest()


def sha256_file(path: Path) -> str:
  h = hashlib.sha256()
  with path.open("rb") as f:
    for chunk in iter(lambda: f.read(1 << 20), b""):
      h.update(chunk)
  return h.hexdigest()


def is_wsl() -> bool:
  return (
      platform.system() == "Linux"
      and "microsoft" in platform.release().lower()
  )


def to_windows_path(path: Path) -> str:
  res = subprocess.run(
      ["wslpath", "-w", str(path.resolve())],
      capture_output=True,
      text=True,
      check=True,
  )
  return res.stdout.strip()


def probe_java_major(java_exe: str) -> int | None:
  try:
    res = subprocess.run(
        [java_exe, "-version"],
        capture_output=True,
        text=True,
        check=False,
    )
  except OSError:
    return None
  combined = (res.stdout or "") + "\n" + (res.stderr or "")
  m = re.search(r'version\s+"(\d+)(?:\.(\d+))?', combined)
  if not m:
    return None
  major = int(m.group(1))
  if major == 1 and m.group(2):
    major = int(m.group(2))
  return major


def find_jdk(java_home_arg: Path | None) -> tuple[str, str, bool]:
  """Return (java_exe, javac_exe, is_windows_exe)."""
  candidates: list[tuple[Path, bool]] = []
  if java_home_arg:
    win = str(java_home_arg).lower().endswith(".exe") or (
        is_wsl() and str(java_home_arg).startswith("/mnt/")
    )
    candidates.append((java_home_arg, win or platform.system() == "Windows"))

  env_home = os.environ.get("JAVA_HOME")
  if env_home:
    p = Path(env_home)
    candidates.append((p, platform.system() == "Windows"))

  path_java = shutil.which("java")
  if path_java:
    candidates.append((Path(path_java).resolve().parent.parent,
                       platform.system() == "Windows"))

  if platform.system() == "Windows":
    for base in (Path("C:/Program Files/Zulu"), Path("C:/Program Files/Java")):
      if base.is_dir():
        for child in sorted(base.iterdir(), reverse=True):
          candidates.append((child, True))
  elif is_wsl():
    for base in (
        Path("/mnt/c/Program Files/Zulu"),
        Path("/mnt/c/Program Files/Java"),
    ):
      if base.is_dir():
        for child in sorted(base.iterdir(), reverse=True):
          candidates.append((child, True))

  for home, win_exe in candidates:
    suffix = ".exe" if win_exe else ""
    bin_dir = home / "bin" if (home / "bin").is_dir() else home
    java_exe = bin_dir / f"java{suffix}"
    javac_exe = bin_dir / f"javac{suffix}"
    if not java_exe.is_file() or not javac_exe.is_file():
      continue
    major = probe_java_major(str(java_exe))
    if major is not None and major >= MIN_JAVA_MAJOR:
      return str(java_exe), str(javac_exe), win_exe

  raise SystemExit(
      f"ERROR: Could not find a JDK >= {MIN_JAVA_MAJOR} (required for Minecraft 26.1 classfiles).\n"
      "Pass --java-home <path-to-jdk25-or-26> or install JDK 26 (e.g. Zulu 26)."
  )


def fmt_path(path: Path, win_exe: bool) -> str:
  if win_exe and is_wsl():
    return to_windows_path(path)
  return str(path.resolve())


def join_cp(paths: list[Path], win_exe: bool) -> str:
  sep = ";" if win_exe else os.pathsep
  return sep.join(fmt_path(p, win_exe) for p in paths)


def unpack_server_jar(
    server_jar: Path, work_dir: Path, skip_sha_check: bool
) -> tuple[Path, list[Path], str, str]:
  """Unpack Mojang 26.1 bundler server.jar into work_dir; return (inner_jar, libs, bundler_sha1, inner_sha256)."""
  if not server_jar.is_file():
    raise SystemExit(f"ERROR: server jar not found: {server_jar}")

  bundler_sha1 = sha1_file(server_jar)
  with zipfile.ZipFile(server_jar, "r") as zf:
    names = set(zf.namelist())
    if INNER_JAR_ENTRY in names:
      if not skip_sha_check and bundler_sha1 != EXPECTED_BUNDLER_SHA1:
        raise SystemExit(
            f"ERROR: server.jar SHA-1 mismatch:\n"
            f"  got:      {bundler_sha1}\n"
            f"  expected: {EXPECTED_BUNDLER_SHA1}\n"
            f"Pass --skip-sha-check only if intentionally targeting another jar."
        )
      inner_jar = work_dir / "versions" / "26.1" / "server-26.1.jar"
      inner_jar.parent.mkdir(parents=True, exist_ok=True)
      inner_jar.write_bytes(zf.read(INNER_JAR_ENTRY))

      libs: list[Path] = []
      for name in sorted(names):
        if name.startswith("META-INF/libraries/") and name.endswith(".jar"):
          rel = name[len("META-INF/libraries/"):]
          dst = work_dir / "libraries" / rel
          dst.parent.mkdir(parents=True, exist_ok=True)
          dst.write_bytes(zf.read(name))
          libs.append(dst)
    else:
      raise SystemExit(
          f"ERROR: {server_jar} is not a Minecraft 26.1 bundler server.jar "
          f"(missing {INNER_JAR_ENTRY})."
      )

  inner_sha256 = sha256_file(inner_jar)
  if not skip_sha_check and inner_sha256 != EXPECTED_INNER_SHA256:
    raise SystemExit(
        f"ERROR: inner server-26.1.jar SHA-256 mismatch:\n"
        f"  got:      {inner_sha256}\n"
        f"  expected: {EXPECTED_INNER_SHA256}"
    )
  return inner_jar, libs, bundler_sha1, inner_sha256


def extract_loot(inner_jar: Path, inner_sha256: str, out_root: Path) -> None:
  out_dir = out_root / "loot26_1"
  if out_dir.exists():
    shutil.rmtree(out_dir)
  out_dir.mkdir(parents=True, exist_ok=True)
  prefix = "data/minecraft/loot_table/"
  count = 0
  with zipfile.ZipFile(inner_jar, "r") as zf:
    for info in sorted(zf.infolist(), key=lambda i: i.filename):
      if info.filename.startswith(prefix) and info.filename.endswith(".json"):
        rel = info.filename[len(prefix):]
        dst = out_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(zf.read(info.filename))
        count += 1
  manifest = {
      "version": "26.1",
      "data_version": 4786,
      "source_entry": INNER_JAR_ENTRY,
      "source_sha256": inner_sha256,
      "loot_table_count": count,
  }
  (out_dir / "manifest.json").write_text(
      json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
  )
  print(f"[loot26_1] Extracted {count} loot tables")


def extract_recipes(inner_jar: Path, out_root: Path) -> None:
  out_dir = out_root / "recipe26_1"
  if out_dir.exists():
    shutil.rmtree(out_dir)
  out_dir.mkdir(parents=True, exist_ok=True)
  prefix = "data/minecraft/recipe/"
  count = 0
  with zipfile.ZipFile(inner_jar, "r") as zf:
    for info in sorted(zf.infolist(), key=lambda i: i.filename):
      if info.filename.startswith(prefix) and info.filename.endswith(".json"):
        rel = info.filename[len(prefix):]
        dst = out_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(zf.read(info.filename))
        count += 1
  print(f"[recipe26_1] Extracted {count} recipes")


def extract_worldgen(inner_jar: Path, out_root: Path) -> None:
  out_dir = out_root / "worldgen26_1"
  if out_dir.exists():
    shutil.rmtree(out_dir)
  out_dir.mkdir(parents=True, exist_ok=True)
  prefix = "data/minecraft/worldgen/"
  tag_prefix = "data/minecraft/tags/worldgen/biome/"
  nbt_prefix = "data/minecraft/structure/"
  count = 0
  with zipfile.ZipFile(inner_jar, "r") as zf:
    for info in sorted(zf.infolist(), key=lambda i: i.filename):
      if info.filename.endswith(".json") and info.filename.startswith(prefix):
        rel = info.filename[len(prefix):]
        if not any(rel.startswith(cat) for cat in WORLDGEN_CATEGORIES):
          continue
        dst = out_dir / rel
      elif info.filename.endswith(".json") and info.filename.startswith(tag_prefix):
        rel = info.filename[len(tag_prefix):]
        dst = out_dir / "tags" / "biome" / rel
      elif info.filename.endswith(".nbt") and info.filename.startswith(nbt_prefix):
        rel = info.filename[len(nbt_prefix):]
        dst = out_dir / "structure_nbt" / rel
      else:
        continue
      dst.parent.mkdir(parents=True, exist_ok=True)
      dst.write_bytes(zf.read(info.filename))
      count += 1
  print(f"[worldgen26_1] Extracted {count} worldgen assets")


def extract_block_tag_sources(inner_jar: Path, out_dir: Path) -> None:
  prefix = "data/minecraft/tags/block/"
  rows: list[str] = []
  with zipfile.ZipFile(inner_jar, "r") as zf:
    for path in sorted(zf.namelist()):
      if not path.startswith(prefix) or not path.endswith(".json"):
        continue
      data = json.loads(zf.read(path))
      if data.get("replace", False):
        raise SystemExit(f"ERROR: unexpected replace=true in vanilla tag {path}")
      entries: list[str] = []
      for item in data["values"]:
        if isinstance(item, str):
          entries.append(item)
        else:
          entries.append(item["id"] + ("" if item.get("required", True) else "?"))
      rows.append("minecraft:" + path[len(prefix):-5] + "\t" + ",".join(entries))
  out_dir.mkdir(parents=True, exist_ok=True)
  (out_dir / "block_tag_sources.tsv").write_text(
      "\n".join(rows) + "\n", encoding="utf-8", newline="\n"
  )
  print(f"[block26_1] Extracted {len(rows)} vanilla block tag sources")


def compile_java(
    javac_exe: str,
    win_exe: bool,
    classpath: list[Path],
    classes_dir: Path,
    sources: list[Path],
) -> None:
  classes_dir.mkdir(parents=True, exist_ok=True)
  cmd = [
      javac_exe,
      "-cp",
      join_cp(classpath, win_exe),
      "-d",
      fmt_path(classes_dir, win_exe),
      *[fmt_path(s, win_exe) for s in sources],
  ]
  subprocess.run(cmd, check=True)


def run_java(
    java_exe: str,
    win_exe: bool,
    classpath: list[Path],
    main_class: str,
    args: list[str],
) -> None:
  cmd = [
      java_exe,
      "-cp",
      join_cp(classpath, win_exe),
      main_class,
      *args,
  ]
  subprocess.run(cmd, check=True)


def extract_protocol(
    repo_root: Path,
    inner_jar: Path,
    libs: list[Path],
    bundler_sha1: str,
    inner_sha256: str,
    out_root: Path,
    work_dir: Path,
    java_exe: str,
    javac_exe: str,
    win_exe: bool,
) -> None:
  out_dir = out_root / "protocol775"
  out_dir.mkdir(parents=True, exist_ok=True)
  classes_dir = work_dir / "classes_protocol"
  probe_dir = repo_root / "validation" / "protocol775"
  compile_java(
      javac_exe,
      win_exe,
      [inner_jar, *libs],
      classes_dir,
      [probe_dir / "ExportProtocol.java", probe_dir / "VerifyPackets.java"],
  )
  run_java(
      java_exe,
      win_exe,
      [classes_dir, inner_jar, *libs],
      "ExportProtocol",
      [fmt_path(out_dir, win_exe)],
  )
  hashes: dict[str, str] = {}
  for f in sorted(out_dir.iterdir(), key=lambda p: p.name):
    if f.is_file() and f.name != "manifest.json":
      hashes[f.name] = sha256_file(f)
  manifest = {
      "version": "26.1",
      "protocol": 775,
      "data_version": 4786,
      "source": "Official unmodified Mojang dedicated server, vanilla pack, no experiments or external datapacks",
      "bundler_sha1": bundler_sha1,
      "server_inner_sha256": inner_sha256,
      "format": "configuration.bin records: u32 big-endian byte length, VarInt packet id + payload; no TCP framing/compression",
      "configuration": "Enabled features, all full-content synchronized registries (known packs empty), complete vanilla tags; finish_configuration sent separately",
      "hashes_sha256": hashes,
  }
  (out_dir / "manifest.json").write_text(
      json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
  )
  print(f"[protocol775] Exported {len(hashes)} protocol files + manifest.json")


def extract_block_metadata(
    repo_root: Path,
    inner_jar: Path,
    libs: list[Path],
    bundler_sha1: str,
    inner_sha256: str,
    out_root: Path,
    work_dir: Path,
    java_exe: str,
    javac_exe: str,
    win_exe: bool,
) -> None:
  out_dir = out_root / "block26_1"
  out_dir.mkdir(parents=True, exist_ok=True)
  extract_block_tag_sources(inner_jar, out_dir)

  probe_dir = repo_root / "validation" / "vanilla26_1"
  classes_dir = work_dir / "classes_block"
  compile_java(
      javac_exe,
      win_exe,
      [inner_jar, *libs],
      classes_dir,
      [
          probe_dir / "BlockInventoryProbe.java",
          probe_dir / "BlockBasicProbe.java",
          probe_dir / "BlockTagsProbe.java",
      ],
  )

  inv_out = out_dir / "block_inventory.tsv"
  run_java(
      java_exe,
      win_exe,
      [classes_dir, inner_jar, *libs],
      "BlockInventoryProbe",
      [fmt_path(inv_out, win_exe)],
  )
  inv_rows = inv_out.read_text(encoding="utf-8").splitlines()
  inv_manifest = {
      "version": "26.1",
      "jar_sha1": bundler_sha1,
      "extracted_classes_jar_sha256": inner_sha256,
      "inventory_sha256": sha256_file(inv_out),
      "rows": len(inv_rows),
      "columns": [
          "block_id",
          "name",
          "java_class",
          "default_properties",
          "state_count",
          "random_tick_state_count",
          "block_entity_state_count",
      ],
  }
  (out_dir / "manifest.json").write_text(
      json.dumps(inv_manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
  )

  basics_out = out_dir / "block_basics.tsv"
  states_out = out_dir / "block_state_basics.tsv"
  run_java(
      java_exe,
      win_exe,
      [classes_dir, inner_jar, *libs],
      "BlockBasicProbe",
      [fmt_path(basics_out, win_exe), fmt_path(states_out, win_exe)],
  )

  tags_out = out_dir / "block_tags.tsv"
  run_java(
      java_exe,
      win_exe,
      [classes_dir, inner_jar, *libs],
      "BlockTagsProbe",
      [fmt_path(tags_out, win_exe)],
  )
  tags_rows = tags_out.read_text(encoding="utf-8").splitlines()
  tags_manifest = {
      "version": "26.1",
      "jar_sha1": bundler_sha1,
      "classes_sha256": inner_sha256,
      "tags_sha256": sha256_file(tags_out),
      "rows": len(tags_rows),
  }
  (out_dir / "tags_manifest.json").write_text(
      json.dumps(tags_manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
  )
  print(
      f"[block26_1] Exported inventory ({len(inv_rows)} blocks), basics, "
      f"state basics, and tags ({len(tags_rows)} tags)"
  )


def extract_light_metadata(
    repo_root: Path,
    inner_jar: Path,
    libs: list[Path],
    bundler_sha1: str,
    inner_sha256: str,
    out_root: Path,
    work_dir: Path,
    java_exe: str,
    javac_exe: str,
    win_exe: bool,
) -> None:
  out_dir = out_root / "light26_1"
  out_dir.mkdir(parents=True, exist_ok=True)

  reg_inc = repo_root / "src" / "generated" / "blocks_registry.inc"
  src_text = reg_inc.read_text(encoding="utf-8")
  names = sorted(
      set(
          re.findall(
              r'const\s+Block\s+[A-Za-z0-9_]+\s*\{\s*"(minecraft:[^"]+)"',
              src_text,
          )
      )
  )
  names_path = out_dir / "block_names.txt"
  names_path.write_text("\n".join(names) + "\n", encoding="utf-8", newline="\n")

  probe_dir = repo_root / "validation" / "vanilla26_1"
  classes_dir = work_dir / "classes_light"
  compile_java(
      javac_exe,
      win_exe,
      [inner_jar, *libs],
      classes_dir,
      [
          probe_dir / "LightMetadataProbe.java",
          probe_dir / "LightOcclusionProbe.java",
      ],
  )

  light_out = out_dir / "block_light.tsv"
  run_java(
      java_exe,
      win_exe,
      [classes_dir, inner_jar, *libs],
      "LightMetadataProbe",
      [fmt_path(names_path, win_exe), fmt_path(light_out, win_exe)],
  )

  faces_out = out_dir / "block_light_faces.tsv"
  run_java(
      java_exe,
      win_exe,
      [classes_dir, inner_jar, *libs],
      "LightOcclusionProbe",
      [fmt_path(names_path, win_exe), fmt_path(faces_out, win_exe)],
  )

  light_rows = len(light_out.read_text(encoding="utf-8").splitlines())
  face_rows = len(faces_out.read_text(encoding="utf-8").splitlines())
  manifest = {
      "jar_sha1": bundler_sha1,
      "extracted_classes_jar_sha256": inner_sha256,
      "java": java_exe,
      "names_sha256": sha256_file(names_path),
      "tsv_sha256": sha256_file(light_out),
      "rows": light_rows,
      "faces_sha256": sha256_file(faces_out),
      "face_rows": face_rows,
  }
  (out_dir / "manifest.json").write_text(
      json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n"
  )
  print(
      f"[light26_1] Exported {light_rows} light states and {face_rows} occlusion faces"
  )


def extract_client_textures(client_jar: Path, out_root: Path) -> None:
  if not client_jar.is_file():
    raise SystemExit(f"ERROR: client jar not found: {client_jar}")
  out_dir = out_root / "textures" / "block"
  out_dir.mkdir(parents=True, exist_ok=True)
  with zipfile.ZipFile(client_jar, "r") as zf:
    for name in CLIENT_TEXTURE_NAMES:
      entry = f"assets/minecraft/textures/block/{name}.png"
      if entry not in zf.namelist():
        raise SystemExit(f"ERROR: missing texture in client jar: {entry}")
      (out_dir / f"{name}.png").write_bytes(zf.read(entry))
  print(f"[textures] Extracted {len(CLIENT_TEXTURE_NAMES)} block textures")


def main() -> None:
  repo_root = Path(__file__).resolve().parent.parent
  parser = argparse.ArgumentParser(
      description="Extract TuffMC vanilla 26.1 assets from official Minecraft JARs."
  )
  parser.add_argument(
      "--server-jar",
      type=Path,
      default=repo_root / "validation" / "vanilla26_1" / "server.jar",
      help="Path to official Minecraft 26.1 server.jar (bundler JAR).",
  )
  parser.add_argument(
      "--client-jar",
      type=Path,
      default=None,
      help="Optional path to official Minecraft 26.1 client JAR (for tuff_client textures).",
  )
  parser.add_argument(
      "--out",
      type=Path,
      default=repo_root / "assets",
      help="Output assets directory (default: <repo>/assets).",
  )
  parser.add_argument(
      "--java-home",
      type=Path,
      default=None,
      help="Optional JDK 25+ home directory (auto-detected if omitted).",
  )
  parser.add_argument(
      "--only",
      type=str,
      default=None,
      help="Comma-separated subset: loot,recipe,worldgen,protocol,block,light,textures.",
  )
  parser.add_argument(
      "--skip-sha-check",
      action="store_true",
      help="Skip pinned 26.1 SHA-1/SHA-256 verification.",
  )
  args = parser.parse_args()

  all_server_targets = {"loot", "recipe", "worldgen", "protocol", "block", "light"}
  if args.only:
    selected = {s.strip().lower() for s in args.only.split(",") if s.strip()}
    valid = all_server_targets | {"textures"}
    unknown = selected - valid
    if unknown:
      raise SystemExit(f"ERROR: unknown --only target(s): {', '.join(sorted(unknown))}")
  else:
    selected = set(all_server_targets)
    if args.client_jar is not None:
      selected.add("textures")

  args.out.mkdir(parents=True, exist_ok=True)

  if selected & all_server_targets:
    needs_java = bool(selected & {"protocol", "block", "light"})
    java_exe = javac_exe = ""
    win_exe = False
    if needs_java:
      java_exe, javac_exe, win_exe = find_jdk(args.java_home)
      print(f"[jdk] Using {java_exe}")

    # On WSL invoking Windows java.exe, keep temp dir inside repo-local scratch
    # or WSL path accessible via wslpath -w so javac/java.exe can read/write it.
    tmp_parent: Path | None = None
    if needs_java and win_exe and is_wsl():
      tmp_parent = repo_root / "build-extract-tmp"
      tmp_parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix="tuff_extract_", dir=str(tmp_parent) if tmp_parent else None
    ) as tmp:
      work_dir = Path(tmp)
      inner_jar, libs, bundler_sha1, inner_sha256 = unpack_server_jar(
          args.server_jar, work_dir, args.skip_sha_check
      )
      if "loot" in selected:
        extract_loot(inner_jar, inner_sha256, args.out)
      if "recipe" in selected:
        extract_recipes(inner_jar, args.out)
      if "worldgen" in selected:
        extract_worldgen(inner_jar, args.out)
      if "protocol" in selected:
        extract_protocol(
            repo_root, inner_jar, libs, bundler_sha1, inner_sha256,
            args.out, work_dir, java_exe, javac_exe, win_exe
        )
      if "block" in selected:
        extract_block_metadata(
            repo_root, inner_jar, libs, bundler_sha1, inner_sha256,
            args.out, work_dir, java_exe, javac_exe, win_exe
        )
      if "light" in selected:
        extract_light_metadata(
            repo_root, inner_jar, libs, bundler_sha1, inner_sha256,
            args.out, work_dir, java_exe, javac_exe, win_exe
        )
    if tmp_parent is not None and tmp_parent.exists():
      shutil.rmtree(tmp_parent, ignore_errors=True)

  if "textures" in selected:
    if args.client_jar is None:
      raise SystemExit("ERROR: --only textures requires --client-jar <path>")
    extract_client_textures(args.client_jar, args.out)

  print(f"Done! Vanilla 26.1 assets ready in {args.out}")


if __name__ == "__main__":
  main()
