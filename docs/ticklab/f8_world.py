"""Prepare a new F8 region from the original fix5 schematic and an empty 26.1 region."""

import argparse
import copy
import hashlib
import io
import struct
import zlib
from collections import defaultdict
from pathlib import Path

import nbtlib as nbt

FIX5 = "334dae93ea8f0c0eca5755f5007cd2b082ee5a6a8e40f188dcc5a4f78042beb2"


def delayed_wiring():
    # The six identical fire-charge circuits use schematic-local coordinates.
    changes = {}
    for y in range(12, 48, 7):
        changes[161, y, 82] = ("observer", dict(facing="north", powered="false"))
        changes[161, y+1, 81] = ("air", {})
        changes[161, y, 83] = ("white_concrete", {})
        for x, z in [(162, 83), (163, 83), (163, 82), (163, 81), (162, 81)]:
            changes[x, y+1, z] = ("white_stained_glass", {})
        for x, dy, z, sides in [
            (161, 1, 83, dict(east="up", west="side")),
            (162, 2, 83, dict(east="side", west="side")),
            (163, 2, 83, dict(west="side", north="side")),
            (163, 2, 82, dict(north="side", south="side")),
            (163, 2, 81, dict(south="side", west="side")),
        ]:
            props = dict.fromkeys(["north", "east", "south", "west"], "none")
            props.update(sides, power="0")
            changes[x, y+dy, z] = ("redstone_wire", props)
        changes[162, y+2, 81] = ("repeater", dict(facing="east", delay="1", powered="false", locked="false"))
    return changes


def sections(region):
    width, height, depth = (int(region["Size"][axis]) for axis in "xyz")
    palette = [(str(v["Name"]).split(":")[1], v.get("Properties", {})) for v in region["BlockStatePalette"]]
    words = [int(v) % (1 << 64) for v in region["BlockStates"]]
    bits = max(2, (len(palette) - 1).bit_length())
    edits = delayed_wiring()
    result = defaultdict(dict)
    for i in range(width * height * depth):
        word, offset = divmod(i * bits, 64)
        value = words[word] >> offset
        if offset + bits > 64:
            value |= words[word+1] << (64 - offset)
        x, y, z = i % width, i // (width * depth), i // width % depth
        name, props = edits.get((x, y, z), palette[value & ((1 << bits) - 1)])
        if name != "air":
            index = x % 16 + (z % 16) * 16 + (y % 16) * 256
            result[x//16 + 32*(z//16), 4 + y//16][index] = name, tuple(sorted(props.items()))
    # The measured template inherited 925 extra blocks from chunk zero in 26
    # empty sections. Preserve that layout even if the void base preloads a
    # different set of chunks. Never duplicate block entities.
    for idx in [8, 9, 40, 41, 72, 73, 104, 105, 136]:
        result[idx, 7] = result[0, 7]
    for idx in [10, 42, 74, 106]:
        for section in range(4, 8):
            result[idx, section] = result[0, section]
    result[168, 4] = result[0, 4]
    return result


def states(blocks):
    ids = {("air", ()): 0}
    for state in blocks.values():
        ids.setdefault(state, len(ids))
    palette = nbt.List[nbt.Compound]()
    for name, props in ids:
        tag = nbt.Compound({"Name": nbt.String("minecraft:" + name)})
        if props:
            tag["Properties"] = nbt.Compound({k: nbt.String(v) for k, v in props})
        palette.append(tag)
    bits = max(4, (len(ids)-1).bit_length())
    per_word = 64 // bits
    words = [0] * ((4096 + per_word - 1) // per_word)
    for pos, state in blocks.items():
        words[pos // per_word] |= ids[state] << ((pos % per_word) * bits)
    signed = [v - (1 << 64) if v >= 1 << 63 else v for v in words]
    return nbt.Compound({"palette": palette, "data": nbt.LongArray(signed)})


def empty_chunks(data):
    # The archived void base has a stone palette entry in chunk 101 below the build.
    archived = hashlib.sha256(data).hexdigest() == "873887ffcc8ad380032b0db6d84674e919fa1989fc808609ba22aa25d19d3fba"
    for idx in range(1024):
        start = int.from_bytes(data[4*idx:4*idx+3], "big") * 4096
        if not start:
            continue
        size, compression = struct.unpack_from(">IB", data, start)
        if compression != 2:
            raise ValueError("Expected a zlib-compressed region")
        chunk = nbt.File.parse(io.BytesIO(zlib.decompress(data[start+5:start+4+size])))
        if chunk["block_entities"] or not archived and any(
            block["Name"] != "minecraft:air"
            for section in chunk["sections"]
            for block in section.get("block_states", {}).get("palette", [])
        ):
            raise ValueError("Expected an empty void region")
        yield idx, chunk


def encode(chunks):
    result = bytearray(8192)
    for idx, chunk in chunks.items():
        stream = io.BytesIO()
        chunk.write(stream)
        payload = zlib.compress(stream.getvalue(), 3)
        record = struct.pack(">IB", len(payload)+1, 2) + payload
        record += bytes(-len(record) % 4096)
        struct.pack_into(">I", result, 4*idx, (len(result)//4096)*256 + len(record)//4096)
        result.extend(record)
    return result


def prepare(schematic, blank):
    if hashlib.sha256(schematic.read_bytes()).hexdigest() != FIX5:
        raise ValueError("The F8 wiring patch requires the original fix5 schematic")
    region = next(iter(nbt.load(schematic)["Regions"].values()))
    blocks = sections(region)
    chunks = dict(empty_chunks(blank.read_bytes()))
    template = chunks[0]
    for z in range(6):
        for x in range(11):
            idx = x + z*32
            chunk = chunks[idx] = copy.deepcopy(chunks.get(idx, template))
            chunk.update(xPos=nbt.Int(x), zPos=nbt.Int(z), isLightOn=nbt.Byte(0))
            chunk.pop("Heightmaps", None)
            for section in chunk["sections"]:
                section.pop("SkyLight", None)
                section.pop("BlockLight", None)
                content = blocks.pop((idx, int(section["Y"])), None)
                if content:
                    section["block_states"] = states(content)
    if blocks:
        raise ValueError("Void region is missing sections used by F8")
    for entity in region["TileEntities"]:
        entity["y"] = nbt.Int(entity["y"] + 64)
        idx = int(entity["x"])//16 + 32*(int(entity["z"])//16)
        chunks[idx]["block_entities"].append(entity)
    return encode(chunks)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("schematic", "blank_region", "new_region"):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    data = prepare(args.schematic, args.blank_region)
    with args.new_region.open("xb") as stream:
        stream.write(data)
    print(hashlib.sha256(data).hexdigest())
