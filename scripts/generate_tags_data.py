#!/usr/bin/env python3
"""Generate strongly-typed 26.1 tag enums and vanilla tag tables for TuffMC.

Read-only inputs:
- assets/protocol775/configuration.bin (pid=13 update_tags: block, item, entity_type, worldgen/biome)
- assets/protocol775/{blocks,items,entities,biomes}.tsv
- assets/block26_1/block_tag_sources.tsv
- assets/worldgen26_1/tags/biome/**/*.json
- Java 26.1 read-only sources:
    net/minecraft/tags/{EntityTypeTags,ItemTags,StructureTags}.java
    net/minecraft/data/tags/{EntityTypeTagsProvider,VanillaItemTagsProvider,BlockItemTagsProvider,StructureTagsProvider}.java
    net/minecraft/world/entity/EntityType.java
    net/minecraft/world/level/levelgen/structure/BuiltinStructures.java

Generated outputs:
- include/tuff/generated/tags.hpp
- src/generated/vanilla_tags_data.inc
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
from typing import Iterable

ROOT = pathlib.Path(__file__).resolve().parent.parent


def find_assets_dir(explicit: pathlib.Path | None) -> pathlib.Path:
    if explicit is not None:
        return explicit
    local = ROOT / "assets"
    if (local / "protocol775/configuration.bin").is_file():
        return local
    fallback = pathlib.Path("/home/zhddsj/cpp/redstone-cpp/assets")
    if (fallback / "protocol775/configuration.bin").is_file():
        return fallback
    raise RuntimeError("Could not locate assets/protocol775/configuration.bin")


def find_java_dir(explicit: pathlib.Path | None) -> pathlib.Path:
    if explicit is not None:
        return explicit
    candidates = [
        pathlib.Path("/mnt/f/source/minecraft-merged-07da9a845a-26.1-sources/net/minecraft"),
        ROOT.parent / "net/minecraft",
    ]
    for c in candidates:
        if (c / "tags/StructureTags.java").is_file():
            return c
    raise RuntimeError("Could not locate read-only Java 26.1 net/minecraft sources")


def read_varint(buf: bytes, pos: int) -> tuple[int, int]:
    val = 0
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7


def read_str(buf: bytes, pos: int) -> tuple[str, int]:
    length, pos = read_varint(buf, pos)
    return buf[pos : pos + length].decode("utf-8"), pos + length


def load_tsv_names(path: pathlib.Path) -> list[str]:
    names: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        idx_str, name = line.split("\t", 1)
        idx = int(idx_str)
        if idx != len(names):
            raise RuntimeError(f"Non-contiguous TSV index {idx} != {len(names)} in {path}")
        names.append(name)
    return names


def extract_configuration_tags(
    config_bin: pathlib.Path, registries_names: dict[str, list[str]]
) -> dict[str, dict[str, list[str]]]:
    data = config_bin.read_bytes()
    pos = 0
    result: dict[str, dict[str, list[str]]] = {}
    while pos < len(data):
        pkt_len = int.from_bytes(data[pos : pos + 4], "big")
        pos += 4
        chunk = data[pos : pos + pkt_len]
        pos += pkt_len
        pid, q = read_varint(chunk, 0)
        if pid != 13:
            continue
        reg_count, q = read_varint(chunk, q)
        for _ in range(reg_count):
            reg_name, q = read_str(chunk, q)
            tag_count, q = read_varint(chunk, q)
            names = registries_names.get(reg_name)
            tmap: dict[str, list[str]] = {}
            for _ in range(tag_count):
                tag_name, q = read_str(chunk, q)
                entry_count, q = read_varint(chunk, q)
                ids: list[int] = []
                for _ in range(entry_count):
                    eid, q = read_varint(chunk, q)
                    ids.append(eid)
                if names is not None:
                    tmap[tag_name] = sorted({names[eid] for eid in ids})
            if names is not None:
                result[reg_name] = dict(sorted(tmap.items()))
    return result


def resolve_tag_definitions(
    definitions: dict[str, list[str]], valid_elements: set[str]
) -> dict[str, list[str]]:
    """Mirror Mojang TagLoader topological resolution for verification."""
    edges: dict[str, set[str]] = {k: set() for k in definitions}

    def reaches(src: str, target: str, seen: set[str]) -> bool:
        if src == target:
            return True
        if src in seen:
            return False
        seen.add(src)
        return any(reaches(nxt, target, seen) for nxt in edges.get(src, ()))

    for required in (True, False):
        for tid, entries in definitions.items():
            for raw in entries:
                is_req = not raw.endswith("?")
                tok = raw[:-1] if not is_req else raw
                if tok.startswith("#") and is_req == required:
                    dep = tok[1:]
                    if not reaches(dep, tid, set()):
                        edges.setdefault(tid, set()).add(dep)

    resolved: dict[str, list[str]] = {}
    visited: set[str] = set()

    def build(tid: str) -> None:
        if tid in visited:
            return
        visited.add(tid)
        for dep in sorted(edges.get(tid, ())):
            build(dep)
        if tid not in definitions:
            return
        vals: set[str] = set()
        for raw in definitions[tid]:
            is_req = not raw.endswith("?")
            tok = raw[:-1] if not is_req else raw
            if tok.startswith("#"):
                dep = tok[1:]
                if dep in resolved:
                    vals.update(resolved[dep])
                elif is_req:
                    raise RuntimeError(f"{tid}: missing required tag #{dep}")
            else:
                if tok in valid_elements:
                    vals.add(tok)
                elif is_req:
                    raise RuntimeError(f"{tid}: missing required element {tok}")
        resolved[tid] = sorted(vals)

    for tid in sorted(definitions):
        build(tid)
    return dict(sorted(resolved.items()))


def load_block_sources(path: pathlib.Path) -> dict[str, list[str]]:
    out: dict[str, list[str]] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.rstrip("\r\n")
        if not line:
            continue
        if "\t" in line:
            tag_id, entries_str = line.split("\t", 1)
        else:
            tag_id, entries_str = line, ""
        out[tag_id] = [e for e in entries_str.split(",") if e]
    return dict(sorted(out.items()))


def load_biome_sources(biome_tags_dir: pathlib.Path) -> dict[str, list[str]]:
    out: dict[str, list[str]] = {}
    for p in sorted(biome_tags_dir.rglob("*.json")):
        rel = p.relative_to(biome_tags_dir).with_suffix("").as_posix()
        tag_id = f"minecraft:{rel}"
        doc = json.loads(p.read_text(encoding="utf-8"))
        entries: list[str] = []
        for item in doc.get("values", []):
            if isinstance(item, str):
                entries.append(item)
            elif isinstance(item, dict):
                eid = item["id"]
                req = item.get("required", True)
                entries.append(eid if req else f"{eid}?")
            else:
                raise RuntimeError(f"Unexpected biome tag entry in {p}: {item}")
        out[tag_id] = entries
    return dict(sorted(out.items()))


def parse_tag_keys(path: pathlib.Path) -> dict[str, str]:
    text = path.read_text(encoding="utf-8")
    mapping: dict[str, str] = {}
    for field, name in re.findall(
        r"TagKey<.*?>\s+([A-Z0-9_]+)\s*=\s*(?:create|bind)\(\s*\"([a-z0-9_./-]+)\"\s*\)",
        text,
    ):
        mapping[field] = f"minecraft:{name}"
    return mapping


def parse_builtin_structures(path: pathlib.Path) -> tuple[dict[str, str], list[str]]:
    text = path.read_text(encoding="utf-8")
    mapping: dict[str, str] = {}
    names: list[str] = []
    for field, name in re.findall(
        r"ResourceKey<Structure>\s+([A-Z0-9_]+)\s*=\s*createKey\(\s*\"([a-z0-9_./-]+)\"\s*\)",
        text,
    ):
        full = f"minecraft:{name}"
        mapping[field] = full
        names.append(full)
    return mapping, sorted(set(names))


def parse_entity_field_map(path: pathlib.Path, valid_entities: set[str]) -> dict[str, str]:
    text = path.read_text(encoding="utf-8")
    mapping: dict[str, str] = {}
    for field, name in re.findall(
        r"public static final EntityType<[^>]+>\s*([A-Z0-9_]+)\s*=\s*register\(\s*\"([a-z0-9_]+)\"",
        text,
    ):
        mapping[field] = f"minecraft:{name}"
    for ent in valid_entities:
        short = ent.split(":", 1)[1].upper()
        mapping.setdefault(short, ent)
    return mapping


def split_java_tag_chains(body: str) -> list[tuple[str, str]]:
    """Return list of (tag_expr, rest_of_chain) for `this.tag(...)...;` statements."""
    chains: list[tuple[str, str]] = []
    # Match statements starting with `this.tag(` up to `;` (preserving final `)`)
    for m in re.finditer(r"this\.tag\(([^;]+);", body, re.S):
        stmt = m.group(1)
        # First argument is up to the matching ')' of this.tag(...)
        depth = 1
        idx = 0
        while idx < len(stmt) and depth > 0:
            if stmt[idx] == "(":
                depth += 1
            elif stmt[idx] == ")":
                depth -= 1
            idx += 1
        tag_arg = stmt[: idx - 1].strip()
        chain = stmt[idx:].strip()
        chains.append((tag_arg, chain))
    return chains


def parse_chain_tokens(
    chain: str,
    tag_map: dict[str, str],
    elem_map: dict[str, str],
    tag_prefix: str,
    elem_prefix: str,
) -> list[str]:
    tokens: list[str] = []
    pos = 0
    while pos < len(chain):
        m = re.search(r"\.(add|addTag|addOptional|addOptionalTag)\(", chain[pos:])
        if not m:
            break
        method = m.group(1)
        arg_start = pos + m.end()
        depth = 1
        i = arg_start
        while i < len(chain) and depth > 0:
            if chain[i] == "(":
                depth += 1
            elif chain[i] == ")":
                depth -= 1
            i += 1
        args_str = chain[arg_start : i - 1]
        pos = i
        if method in ("addTag", "addOptionalTag"):
            for ref in re.findall(rf"{re.escape(tag_prefix)}\.([A-Z0-9_]+)", args_str):
                if ref not in tag_map:
                    raise RuntimeError(f"Unknown tag ref {tag_prefix}.{ref}")
                tok = "#" + tag_map[ref]
                if method == "addOptionalTag":
                    tok += "?"
                tokens.append(tok)
        else:
            for ref in re.findall(rf"{re.escape(elem_prefix)}\.([A-Z0-9_]+)", args_str):
                if ref not in elem_map:
                    raise RuntimeError(f"Unknown elem ref {elem_prefix}.{ref}")
                tok = elem_map[ref]
                if method == "addOptional":
                    tok += "?"
                tokens.append(tok)
    return tokens


def load_structure_tags(
    java_dir: pathlib.Path, assets_dir: pathlib.Path
) -> tuple[dict[str, list[str]], dict[str, list[str]], list[str]]:
    tag_map = parse_tag_keys(java_dir / "tags/StructureTags.java")
    elem_map, structure_names = parse_builtin_structures(
        java_dir / "world/level/levelgen/structure/BuiltinStructures.java"
    )
    # Cross-check with assets/worldgen26_1/structure/ if present
    struct_dir = assets_dir / "worldgen26_1/structure"
    if struct_dir.is_dir():
        disk_names = sorted(
            f"minecraft:{p.stem}" for p in struct_dir.glob("*.json")
        )
        if set(disk_names) != set(structure_names):
            raise RuntimeError(
                f"Structure mismatch between BuiltinStructures.java and {struct_dir}: "
                f"{set(disk_names) ^ set(structure_names)}"
            )

    provider_text = (java_dir / "data/tags/StructureTagsProvider.java").read_text(
        encoding="utf-8"
    )
    sources: dict[str, list[str]] = {t: [] for t in tag_map.values()}
    for tag_arg, chain in split_java_tag_chains(provider_text):
        m = re.fullmatch(r"StructureTags\.([A-Z0-9_]+)", tag_arg)
        if not m:
            raise RuntimeError(f"Unexpected StructureTags arg: {tag_arg}")
        tag_id = tag_map[m.group(1)]
        sources[tag_id].extend(
            parse_chain_tokens(
                chain, tag_map, elem_map, "StructureTags", "BuiltinStructures"
            )
        )
    sources = dict(sorted(sources.items()))
    resolved = resolve_tag_definitions(sources, set(structure_names))
    return sources, resolved, structure_names


def load_entity_type_sources(
    java_dir: pathlib.Path, entity_names: list[str]
) -> dict[str, list[str]]:
    tag_map = parse_tag_keys(java_dir / "tags/EntityTypeTags.java")
    elem_map = parse_entity_field_map(
        java_dir / "world/entity/EntityType.java", set(entity_names)
    )
    provider_text = (java_dir / "data/tags/EntityTypeTagsProvider.java").read_text(
        encoding="utf-8"
    )
    sources: dict[str, list[str]] = {}
    for tag_arg, chain in split_java_tag_chains(provider_text):
        m = re.fullmatch(r"EntityTypeTags\.([A-Z0-9_]+)", tag_arg)
        if not m:
            raise RuntimeError(f"Unexpected EntityTypeTags arg: {tag_arg}")
        tag_id = tag_map[m.group(1)]
        sources.setdefault(tag_id, []).extend(
            parse_chain_tokens(
                chain, tag_map, elem_map, "EntityTypeTags", "EntityType"
            )
        )
    return dict(sorted(sources.items()))


def load_item_sources_with_fallback(
    java_dir: pathlib.Path,
    item_names: list[str],
    resolved_items: dict[str, list[str]],
) -> dict[str, list[str]]:
    """Extract raw nested item tag sources from VanillaItemTagsProvider where clean;
    fall back to resolved vanilla member lists for tags generated via Java helpers/arrays."""
    tag_map = parse_tag_keys(java_dir / "tags/ItemTags.java")
    elem_map = {name.split(":", 1)[1].upper(): name for name in item_names}
    provider_text = (java_dir / "data/tags/VanillaItemTagsProvider.java").read_text(
        encoding="utf-8"
    )
    candidate_sources: dict[str, list[str]] = {}
    for tag_arg, chain in split_java_tag_chains(provider_text):
        m = re.fullmatch(r"ItemTags\.([A-Z0-9_]+)", tag_arg)
        if not m or m.group(1) not in tag_map:
            continue
        tag_id = tag_map[m.group(1)]
        # Only use parsed chain if it contains no unexpected tokens/arrays
        try:
            tokens = parse_chain_tokens(
                chain, tag_map, elem_map, "ItemTags", "Items"
            )
            if tokens:
                candidate_sources[tag_id] = tokens
        except RuntimeError:
            continue

    # Merge: start from resolved vanilla list for every tag, replace with parsed
    # source ONLY if the merged graph resolves identically to configuration.bin.
    sources = {k: list(v) for k, v in resolved_items.items()}
    for tag_id, tokens in candidate_sources.items():
        if tag_id not in sources:
            continue
        test_defs = dict(sources)
        test_defs[tag_id] = tokens
        try:
            test_res = resolve_tag_definitions(test_defs, set(item_names))
            if test_res.get(tag_id) == resolved_items[tag_id]:
                sources[tag_id] = tokens
        except RuntimeError:
            pass
    return dict(sorted(sources.items()))


def to_pascal_case(tag_id: str) -> str:
    short = tag_id.split(":", 1)[1] if ":" in tag_id else tag_id
    parts = [p for p in re.split(r"[_/.\-]+", short) if p]
    name = "".join(p[0].upper() + p[1:] for p in parts)
    if not name or not (name[0].isalpha() or name[0] == "_"):
        name = "Tag" + name
    return name


def build_enum_entries(tag_names: Iterable[str], kind: str) -> list[tuple[str, str]]:
    seen: dict[str, str] = {}
    entries: list[tuple[str, str]] = []
    for tag_id in sorted(tag_names):
        enum_name = to_pascal_case(tag_id)
        if enum_name in seen:
            raise RuntimeError(
                f"Enum collision in {kind}: {enum_name} for {seen[enum_name]} and {tag_id}"
            )
        seen[enum_name] = tag_id
        entries.append((enum_name, tag_id))
    return entries


def c_str(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def emit_tags_hpp(
    out_path: pathlib.Path,
    enum_specs: list[tuple[str, str, list[tuple[str, str]]]],
    entity_names: list[str],
) -> None:
    lines: list[str] = [
        "#pragma once",
        "// Auto-generated by scripts/generate_tags_data.py. Do not edit manually.",
        "#include <array>",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace tuff {",
        "",
        "enum class EntityTypeId : std::uint16_t {",
    ]
    seen_ent: set[str] = set()
    for idx, ent_id in enumerate(entity_names):
        ident = to_pascal_case(ent_id)
        if ident in seen_ent:
            raise RuntimeError(f"Duplicate EntityTypeId enum {ident}")
        seen_ent.add(ident)
        lines.append(f"  {ident} = {idx}, // {ent_id}")
    lines.extend([
        "};",
        f"inline constexpr std::uint16_t kEntityTypeCount = {len(entity_names)};",
        "",
    ])
    for enum_name, count_name, entries in enum_specs:
        lines.append(f"enum class {enum_name} : std::uint16_t {{")
        for idx, (ident, tag_id) in enumerate(entries):
            lines.append(f"  {ident} = {idx}, // {tag_id}")
        lines.append("};")
        lines.append(
            f"inline constexpr std::uint16_t {count_name} = {len(entries)};"
        )
        lines.append(
            f"inline constexpr std::array<std::string_view, {count_name}> k{enum_name}Names = {{"
        )
        for _, tag_id in entries:
            lines.append(f"    {c_str(tag_id)},")
        lines.append("};")
        lines.append(
            f"constexpr std::string_view tagName({enum_name} tag) noexcept {{"
        )
        lines.append(
            f"  const auto idx = static_cast<std::uint16_t>(tag);"
        )
        lines.append(
            f"  return idx < {count_name} ? k{enum_name}Names[idx] : std::string_view{{}};"
        )
        lines.append("}")
        lines.append("")
    lines.append("} // namespace tuff")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def emit_registry_data_block(
    lines: list[str],
    prefix: str,
    resolved: dict[str, list[str]],
    sources: dict[str, list[str]],
) -> None:
    # Emit flattened member string_views + tag descriptors in sorted tag order
    member_var = f"kBuiltin{prefix}TagMembers"
    tag_var = f"kBuiltin{prefix}Tags"
    src_var = f"kBuiltin{prefix}TagSources"

    members_flat: list[str] = []
    tag_rows: list[tuple[str, int, int]] = []
    for tag_id in sorted(resolved):
        entries = resolved[tag_id]
        tag_rows.append((tag_id, len(members_flat), len(entries)))
        members_flat.extend(entries)

    lines.append(f"static constexpr std::string_view {member_var}[] = {{")
    if members_flat:
        for m in members_flat:
            lines.append(f"    {c_str(m)},")
    else:
        lines.append('    "",')
    lines.append("};")

    lines.append(f"static constexpr BuiltinTagDesc {tag_var}[] = {{")
    for tag_id, offset, count in tag_rows:
        lines.append(f"    {{{c_str(tag_id)}, {offset}, {count}}},")
    lines.append("};")

    lines.append(f"static constexpr BuiltinTagSourceDesc {src_var}[] = {{")
    for tag_id in sorted(sources):
        joined = ",".join(sources[tag_id])
        lines.append(f"    {{{c_str(tag_id)}, {c_str(joined)}}},")
    lines.append("};")
    lines.append("")


def emit_vanilla_tags_inc(
    out_path: pathlib.Path,
    datasets: list[tuple[str, dict[str, list[str]], dict[str, list[str]]]],
    biome_names: list[str],
    structure_names: list[str],
) -> None:
    lines: list[str] = [
        "// Auto-generated by scripts/generate_tags_data.py. Do not edit manually.",
        "struct BuiltinTagDesc { std::string_view name; std::size_t offset; std::size_t count; };",
        "struct BuiltinTagSourceDesc { std::string_view name; std::string_view entries; };",
        "",
        "static constexpr std::string_view kVanillaBiomeNames[] = {",
    ]
    for b in biome_names:
        lines.append(f"    {c_str(b)},")
    lines.append("};")
    lines.append("static constexpr std::string_view kVanillaStructureNames[] = {")
    for s in structure_names:
        lines.append(f"    {c_str(s)},")
    lines.append("};")
    lines.append("")

    for prefix, resolved, sources in datasets:
        emit_registry_data_block(lines, prefix, resolved, sources)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--assets-dir", type=pathlib.Path, default=None)
    parser.add_argument("--java-dir", type=pathlib.Path, default=None)
    args = parser.parse_args()

    assets_dir = find_assets_dir(args.assets_dir)
    java_dir = find_java_dir(args.java_dir)

    block_names = load_tsv_names(assets_dir / "protocol775/blocks.tsv")
    item_names = load_tsv_names(assets_dir / "protocol775/items.tsv")
    entity_names = load_tsv_names(assets_dir / "protocol775/entities.tsv")
    biome_names = load_tsv_names(assets_dir / "protocol775/biomes.tsv")

    cfg = extract_configuration_tags(
        assets_dir / "protocol775/configuration.bin",
        {
            "minecraft:block": block_names,
            "minecraft:item": item_names,
            "minecraft:entity_type": entity_names,
            "minecraft:worldgen/biome": biome_names,
        },
    )

    resolved_blocks = cfg["minecraft:block"]
    resolved_items = cfg["minecraft:item"]
    resolved_entities = cfg["minecraft:entity_type"]
    resolved_biomes = cfg["minecraft:worldgen/biome"]

    assert len(resolved_blocks) == 248, f"Expected 248 block tags, got {len(resolved_blocks)}"
    assert len(resolved_items) == 207, f"Expected 207 item tags, got {len(resolved_items)}"
    assert len(resolved_entities) == 47, f"Expected 47 entity tags, got {len(resolved_entities)}"
    assert len(resolved_biomes) == 68, f"Expected 68 biome tags, got {len(resolved_biomes)}"

    # Load & verify raw sources
    block_sources = load_block_sources(assets_dir / "block26_1/block_tag_sources.tsv")
    if resolve_tag_definitions(block_sources, set(block_names)) != resolved_blocks:
        raise RuntimeError("block_tag_sources.tsv resolution does not match configuration.bin")

    biome_sources = load_biome_sources(assets_dir / "worldgen26_1/tags/biome")
    if resolve_tag_definitions(biome_sources, set(biome_names)) != resolved_biomes:
        raise RuntimeError("worldgen26_1/tags/biome resolution does not match configuration.bin")

    entity_sources = load_entity_type_sources(java_dir, entity_names)
    if resolve_tag_definitions(entity_sources, set(entity_names)) != resolved_entities:
        raise RuntimeError("EntityTypeTagsProvider.java resolution does not match configuration.bin")

    item_sources = load_item_sources_with_fallback(java_dir, item_names, resolved_items)
    if resolve_tag_definitions(item_sources, set(item_names)) != resolved_items:
        raise RuntimeError("Item tag sources resolution does not match configuration.bin")

    structure_sources, resolved_structures, structure_names = load_structure_tags(
        java_dir, assets_dir
    )

    enum_specs = [
        ("BlockTag", "kBlockTagCount", build_enum_entries(resolved_blocks.keys(), "BlockTag")),
        ("ItemTag", "kItemTagCount", build_enum_entries(resolved_items.keys(), "ItemTag")),
        ("EntityTypeTag", "kEntityTypeTagCount", build_enum_entries(resolved_entities.keys(), "EntityTypeTag")),
        ("BiomeTag", "kBiomeTagCount", build_enum_entries(resolved_biomes.keys(), "BiomeTag")),
        ("StructureTag", "kStructureTagCount", build_enum_entries(resolved_structures.keys(), "StructureTag")),
    ]

    tags_hpp = ROOT / "include/tuff/generated/tags.hpp"
    tags_inc = ROOT / "src/generated/vanilla_tags_data.inc"

    emit_tags_hpp(tags_hpp, enum_specs, entity_names)
    emit_vanilla_tags_inc(
        tags_inc,
        [
            ("Block", resolved_blocks, block_sources),
            ("Item", resolved_items, item_sources),
            ("EntityType", resolved_entities, entity_sources),
            ("Biome", resolved_biomes, biome_sources),
            ("Structure", resolved_structures, structure_sources),
        ],
        biome_names,
        structure_names,
    )

    print(
        f"Generated {tags_hpp.relative_to(ROOT)} and {tags_inc.relative_to(ROOT)}: "
        f"blocks={len(resolved_blocks)}, items={len(resolved_items)}, "
        f"entity_types={len(resolved_entities)}, biomes={len(resolved_biomes)}, "
        f"structures={len(resolved_structures)}"
    )


if __name__ == "__main__":
    main()
