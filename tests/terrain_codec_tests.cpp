#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/world/block/entity/block_entity.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/storage_entities.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/item/item.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tuff;
using namespace tuff::terrain;

namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}
void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}
void add(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}
nbt::Tag number(uint8_t type, std::int64_t value) {
  return nbt::Tag::makeIntKind(type, value);
}
nbt::Tag string(std::string value) {
  return nbt::Tag::makeString(value);
}
nbt::Tag list(uint8_t type, std::vector<nbt::Tag> values) {
  return nbt::Tag::makeList(type, std::move(values));
}
std::vector<BlockState> supportedStates() {
  static const auto *known = new std::vector<const Block *>{
      &Blocks::AIR,          &Blocks::GRASS_BLOCK, &Blocks::BEDROCK,
      &Blocks::SLIME_BLOCK,  &Blocks::HONEY_BLOCK, &Blocks::SMOOTH_STONE,
      &Blocks::STONE,        &Blocks::COBBLESTONE, &Blocks::STONE_BRICKS,
      &Blocks::SAND,         &Blocks::REDSTONE_LAMP, &Blocks::OBSIDIAN,
      &Blocks::GLASS,        &Blocks::PISTON,      &Blocks::STICKY_PISTON,
      &Blocks::OBSERVER,     &Blocks::REDSTONE_BLOCK, &Blocks::WATER};
  std::vector<BlockState> result;
  for (const Block *block : *known)
    result.push_back(block->defaultState());
  if (result.size() >= 18)
    return result;
  require(result.size() >= 18, std::string("need enough registered block states, got ") +
                                  std::to_string(result.size()));
  return result;
}

nbt::Tag paletteEntry(const BlockState &state) {
  nbt::Tag result = nbt::Tag::makeCompound();
  add(result, "Name", string(std::string(state.name())));
  const auto properties = state.properties();
  if (!properties.empty()) {
    nbt::Tag values = nbt::Tag::makeCompound();
    for (const auto &[key, value] : properties)
      add(values, key, string(value));
    add(result, "Properties", std::move(values));
  }
  return result;
}
std::vector<std::int64_t> packedData(const std::vector<std::uint16_t> &cells,
                                     unsigned bits) {
  const std::size_t perLong = 64 / bits;
  std::vector<std::int64_t> result((cells.size() + perLong - 1) / perLong, 0);
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1;
  for (std::size_t i = 0; i < cells.size(); ++i) {
    auto &word = result[i / perLong];
    const std::size_t offset = (i % perLong) * bits;
    word = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(word) & ~(mask << offset)) |
        (static_cast<std::uint64_t>(cells[i]) << offset));
  }
  return result;
}

BlockPalettedContainer containerFromSection(const PackedBlockStates &bs) {
  BlockPalettedContainer container(bs.palette[0].state.id());
  if (bs.palette.size() > 1) {
    for (std::size_t i = 0; i < 4096; ++i) {
      container.set(i, bs.palette[bs.cell(i)].state.id(), true);
    }
  }
  return container;
}

nbt::RootTag chunkTemplate() {
  const auto supported = supportedStates();
  nbt::RootTag root{"Level", nbt::Tag::makeCompound()};
  add(root.value, "DataVersion", number(3, 4786));
  add(root.value, "xPos", number(3, -1));
  add(root.value, "zPos", number(3, -1));
  add(root.value, "Status", string("minecraft:full"));
  add(root.value, "Y", number(1, -7));
  add(root.value, "short_width", number(2, 1234));
  add(root.value, "long_width", number(4, 0x123456789LL));

  nbt::Tag section = nbt::Tag::makeCompound();
  add(section, "Y", number(1, 0));
  nbt::Tag states = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> palette;
  for (std::size_t i = 0; i < 16; ++i)
    palette.push_back(paletteEntry(supported[i]));
  add(states, "palette", list(10, std::move(palette)));
  std::vector<std::uint16_t> cells(4096, 0);
  for (std::uint16_t i = 1; i < 15; ++i)
    cells[100 + i] = i;
  cells[4094] = 15;
  cells[4095] = 15;
  add(states, "data", nbt::Tag::makeLongArray(packedData(cells, 4)));
  add(section, "block_states", std::move(states));
  nbt::Tag biomes = nbt::Tag::makeCompound();
  add(biomes, "palette_empty_to_preserve", list(8, {}));
  add(section, "biomes", std::move(biomes));
  add(section, "BlockLight",
      nbt::Tag::makeByteArray(std::vector<std::int8_t>(2048, -1)));

  nbt::Tag untouchedSection = nbt::Tag::makeCompound();
  add(untouchedSection, "Y", number(1, 1));
  nbt::Tag untouchedStates = nbt::Tag::makeCompound();
  add(untouchedStates, "palette",
      list(10, {paletteEntry(supported[17])}));
  add(untouchedSection, "block_states", std::move(untouchedStates));
  nbt::Tag untouchedUnknown = nbt::Tag::makeCompound();
  add(untouchedUnknown, "empty_unknown_list", list(0, {}));
  add(untouchedSection, "untouched_extension", std::move(untouchedUnknown));
  nbt::Tag untouchedSkyLight =
      nbt::Tag::makeByteArray(std::vector<std::int8_t>(2048, 63));
  untouchedSkyLight.asBytes()[123] = 17;
  add(untouchedSection, "SkyLight", std::move(untouchedSkyLight));

  nbt::Tag sections = list(10, {section, untouchedSection});
  add(root.value, "sections", std::move(sections));

  nbt::Tag heightmaps = nbt::Tag::makeCompound();
  add(heightmaps, "WORLD_SURFACE", nbt::Tag::makeLongArray({7, 8, 9}));
  add(root.value, "Heightmaps", std::move(heightmaps));
  add(root.value, "isLightOn", number(1, 1));

  nbt::Tag tick = nbt::Tag::makeCompound();
  add(tick, "i", string("minecraft:stone"));
  add(tick, "x", number(3, -1));
  add(tick, "y", number(3, 64));
  add(tick, "z", number(3, -1));
  add(tick, "t", number(3, 12));
  add(tick, "p", number(3, 7));
  add(root.value, "block_ticks", list(10, {tick}));
  nbt::Tag fluid = tick;
  fluid.put("i", string("minecraft:water"));
  add(root.value, "fluid_ticks", list(10, {fluid}));

  nbt::Tag blockEntity = nbt::Tag::makeCompound();
  add(blockEntity, "id", string("minecraft:chest"));
  add(blockEntity, "x", number(3, -1));
  add(blockEntity, "y", number(3, 64));
  add(blockEntity, "z", number(3, -1));
  add(root.value, "block_entities", list(10, {blockEntity}));

  nbt::Tag unknown = nbt::Tag::makeCompound();
  add(unknown, "nested_empty", list(2, {}));
  add(root.value, "unknown_compound", std::move(unknown));
  add(root.value, "unknown_empty", list(8, {}));
  add(root.value, "structures", [&] {
    nbt::Tag value = nbt::Tag::makeCompound();
    add(value, "starts", nbt::Tag::makeCompound());
    return value;
  }());
  return root;
}
void testNbtBoundaryRoundTrip() {
  nbt::RootTag root{"NamedRoot", nbt::Tag::makeCompound()};
  add(root.value, "byte", number(1, -3));
  add(root.value, "short", number(2, -1234));
  add(root.value, "int", number(3, -123456));
  add(root.value, "long", number(4, -1234567890123LL));
  add(root.value, "empty_strings", list(8, {}));
  add(root.value, "empty_compounds", list(10, {}));
  add(root.value, "empty_unknown", list(0, {}));
  const auto bytes = nbt::writeRoot(root);
  const auto reread = nbt::parseRoot(bytes);
  require(reread.name == root.name &&
              reread.value.asCompound().keys() == root.value.asCompound().keys(),
          "NBT root name and compound order round-trip");
  require(reread.value.get("byte")->type() == 1 &&
              reread.value.get("short")->type() == 2 &&
              reread.value.get("int")->type() == 3 &&
              reread.value.get("long")->type() == 4,
          "NBT integer widths round-trip");
  require(nbt::writeRoot(reread) == bytes,
          "covered normal-value NBT document round-trips byte-identically");
  require(reread.value.get("empty_strings")->listElementType() == 8 &&
              reread.value.get("empty_strings")->asList().empty() &&
              reread.value.get("empty_compounds")->listElementType() == 10 &&
              reread.value.get("empty_compounds")->asList().empty() &&
              reread.value.get("empty_unknown")->listElementType() == 0 &&
              reread.value.get("empty_unknown")->asList().empty(),
          "empty typed lists round-trip");

  nbt::RootTag duplicateOrder{"DuplicateOrder", nbt::Tag::makeCompound()};
  add(duplicateOrder.value, "value", number(1, 7));
  add(duplicateOrder.value, "value", number(1, 7));
  const auto duplicateBytes = nbt::writeRoot(duplicateOrder);
  require(nbt::parseRoot(duplicateBytes).value.get("value")->asNumber() == 7,
          "duplicate key writes preserve single entry");

  // S5D-P2-3: disk writeRoot falls back to empty string for >65535-byte strings
  // (NbtIo.StringFallbackDataOutput), while writeNetworkAny still throws.
  nbt::RootTag longName{std::string(65536, 'n'), nbt::Tag::makeCompound()};
  const auto longNameBytes = nbt::writeRoot(longName);
  require(nbt::parseRoot(longNameBytes).name.empty(),
          "disk writeRoot falls back to empty string for >65535-byte strings");
  bool netLongRejected = false;
  try {
    (void)nbt::writeNetworkAny(nbt::Tag::makeString(std::string(65536, 'n')));
  } catch (const nbt::Error &) {
    netLongRejected = true;
  }
  require(netLongRejected, "network NBT strings longer than uint16 are rejected");

  nbt::Tag deep = number(1, 0);
  for (int i = 0; i < 514; ++i) {
    nbt::Tag parent = nbt::Tag::makeCompound();
    add(parent, "child", std::move(deep));
    deep = std::move(parent);
  }
  nbt::RootTag deepRoot;
  deepRoot.name = "TooDeep";
  deepRoot.value = std::move(deep);
  bool depthRejected = false;
  try {
    (void)nbt::writeRoot(deepRoot);
  } catch (const nbt::Error &) {
    depthRejected = true;
  }
  require(depthRejected, "writer enforces its depth/complexity limit");
}
void testSavedTickPatch() {
  nbt::RootTag root = chunkTemplate();
  TickListPatch patch;
  patch.blockTicks.emplace();
  patch.blockTicks->push_back(
      {"minecraft:stone", -1, 0, -1, 5, 2});
  patch.blockTicks->push_back(
      {"minecraft:stone", 0, 0, 0, -7, -4});
  patch.fluidTicks.emplace();
  std::string error;
  require(patchChunkTicks(root, patch, error), error);
  const auto bytes = nbt::writeRoot(root);
  DecodedChunk decoded = decodeChunkNbt(bytes, {.retainRawBlockEntities = true});
  require(decoded.status == DecodeStatus::Ok &&
              decoded.blockTicks.size() == 2 &&
              decoded.fluidTicks.empty(),
          "tick patch replaces block and clears fluid lists explicitly");
  require(decoded.blockTicks[0].delay == 5 &&
              decoded.blockTicks[1].delay == -7 &&
              decoded.blockTicks[1].priority == -3,
          "tick patch preserves signed delay and clamps priority");
  const nbt::Tag *blockList = decoded.root.value.get("block_ticks");
  require(blockList && !blockList->asList().empty() &&
              !blockList->asList()[0].get("SubTick") &&
              !blockList->asList()[0].get("subTick"),
          "chunk persistence emits no invented SubTick field");

  TickListPatch blockOnly;
  blockOnly.blockTicks.emplace();
  require(patchChunkTicks(root, blockOnly, error), error);
  DecodedChunk recleared = decodeChunkNbt(nbt::writeRoot(root));
  require(recleared.blockTicks.empty() && recleared.fluidTicks.empty(),
          "engaged empty list clears while omitted list stays cleared");
}

void testOptionalBlockStateExtensions() {
  const auto supported = supportedStates();
  for (bool preserve : {false, true}) {
    auto root = chunkTemplate();
    auto &section = root.value.get("sections")->asList()[0];
    auto *states = section.get("block_states");
    add(*states, "extra", string("container"));
    add(states->get("palette")->asList()[1], "extra", string("retained"));
    // Collapse to the old palette's second state. Reindexing must preserve
    // the right extension and remove the obsolete packed data.
    const std::array<SectionBlockPatchEntry, 1> patches{{
        {0, BlockPalettedContainer(supported[1].id())},
    }};
    const auto result = patchBlockSections(root, patches, preserve);
    require(result.edited && result.error.empty(), "single state repack");
    states = section.get("block_states");
    const auto &palette = states->get("palette")->asList();
    require(!states->contains("data") && palette.size() == 1 &&
                palette[0].get("Name")->asStringView() == supported[1].nameView(),
            "collapsed palette contains the requested state only");
    require(states->contains("extra") == preserve &&
                palette[0].contains("extra") == preserve,
            "block_states and palette extensions follow the option");
    if (preserve)
      require(palette[0].get("extra")->asStringView() == "retained",
              "state extension follows the block through reindexing");
  }
}

void testInPlaceBatchEdits() {
  const auto supported = supportedStates();
  const auto bytes = nbt::writeRoot(chunkTemplate());

  DecodedChunk same = decodeChunkNbt(bytes);
  require(same.status == DecodeStatus::Ok, same.detail.c_str());
  const std::int8_t *untouchedSky =
      same.root.value.get("sections")->asList()[1].get("SkyLight")->asBytes().data();
  const nbt::Tag *unknownNode = same.root.value.get("unknown_compound");
  BlockPalettedContainer sameSec0 =
      containerFromSection(*same.sections[0].blockStates);
  sameSec0.set(0, supported[16].id(), true);
  sameSec0.set(1, supported[17].id(), true);
  sameSec0.set(4094, supported[16].id(), true);
  const std::array<SectionBlockPatchEntry, 1> samePatches{{
      {0, std::move(sameSec0)},
  }};
  PatchResult samePatch = patchBlockSections(same.root, samePatches);
  require(samePatch.edited && samePatch.error.empty() &&
              samePatch.repackedSections == 1,
          "three edits in one section share one final repack");
  require(same.root.value.get("sections")->asList()[1].get("SkyLight")->asBytes().data() ==
              untouchedSky &&
              same.root.value.get("unknown_compound") == unknownNode,
          "in-place section edit leaves untouched payload and root nodes owned in place");
  auto stateAt = [](const PackedBlockStates &bs, std::size_t idx) -> BlockState {
    return bs.palette[bs.cell(idx)].state;
  };
  DecodedChunk sameChanged = decodeChunkNbt(encodeChunkNbt(same.root));
  require(sameChanged.status == DecodeStatus::Ok &&
              stateAt(*sameChanged.sections[0].blockStates, 0) == supported[16] &&
              stateAt(*sameChanged.sections[0].blockStates, 1) == supported[17] &&
              stateAt(*sameChanged.sections[0].blockStates, 4094) == supported[16] &&
              sameChanged.sections[0].blockStates->bitsPerEntry == 5,
          "one-section batch applies every final cell value");

  DecodedChunk different = decodeChunkNbt(bytes);
  const nbt::Tag *differentUnknown =
      different.root.value.get("unknown_compound");
  BlockPalettedContainer diffSec0 =
      containerFromSection(*different.sections[0].blockStates);
  diffSec0.set(2, supported[16].id(), true);
  BlockPalettedContainer diffSec1(supported[17].id());
  diffSec1.set(5, supported[6].id(), true);
  const std::array<SectionBlockPatchEntry, 2> differentPatches{{
      {0, std::move(diffSec0)},
      {1, std::move(diffSec1)},
  }};
  PatchResult differentPatch =
      patchBlockSections(different.root, differentPatches);
  require(differentPatch.edited &&
              differentPatch.repackedSections == 2,
          "edits in two sections repack each affected section once");
  require(different.root.value.get("unknown_compound") == differentUnknown,
          "multi-section in-place edit does not replace the root DOM");
  DecodedChunk differentChanged =
      decodeChunkNbt(encodeChunkNbt(different.root));
  require(differentChanged.status == DecodeStatus::Ok &&
              stateAt(*differentChanged.sections[0].blockStates, 2) == supported[16] &&
              stateAt(*differentChanged.sections[1].blockStates, 5) == supported[6],
          "different-section batch reaches both final packed arrays");

  DecodedChunk noOp = decodeChunkNbt(bytes);
  const std::int8_t *noOpSky =
      noOp.root.value.get("sections")->asList()[1].get("SkyLight")->asBytes().data();
  const std::int64_t *noOpData =
      noOp.root.value.get("sections")->asList()[0].get("block_states")
          ->get("data")->asLongs().data();
  PatchResult emptyNoOp = patchBlockSections(noOp.root, {});
  require(!emptyNoOp.edited && emptyNoOp.repackedSections == 0,
          "empty section patch reports no repacked sections");
  const SectionBlockPatchEntry missingAirPatch{
      2, BlockPalettedContainer(supported[0].id())};
  PatchResult airNoOp =
      patchBlockSections(noOp.root, std::span<const SectionBlockPatchEntry>(&missingAirPatch, 1));
  require(!airNoOp.edited && airNoOp.error.empty() &&
              airNoOp.repackedSections == 0,
          "uniform-air patch on missing section is a clean no-op");
  require(encodeChunkNbt(noOp.root) == bytes &&
              noOp.root.value.get("sections")->asList()[1].get("SkyLight")->asBytes().data() ==
                  noOpSky &&
              noOp.root.value.get("sections")->asList()[0].get("block_states")
                      ->get("data")->asLongs().data() == noOpData,
          "batch no-op preserves packed payload addresses and bytes");

  DecodedChunk moved = decodeChunkNbt(bytes);
  EditResult movedEdit =
      setBlockState(std::move(moved), 0, 0, supported[16]);
  require(movedEdit.edited,
          "move-owned compatibility wrapper edits without cloning its root");
}

void testSectionPatchBatchValidationAndAtomicity() {
  const auto supported = supportedStates();
  const auto bytes = nbt::writeRoot(chunkTemplate());

  DecodedChunk chunk = decodeChunkNbt(bytes);
  BlockPalettedContainer sec0First =
      containerFromSection(*chunk.sections[0].blockStates);
  sec0First.set(0, supported[16].id(), true);
  BlockPalettedContainer sec0Last =
      containerFromSection(*chunk.sections[0].blockStates);
  sec0Last.set(1, supported[17].id(), true);
  sec0Last.set(0, supported[15].id(), true);
  BlockPalettedContainer sec1(supported[17].id());
  sec1.set(7, supported[0].id(), true);

  const std::array<SectionBlockPatchEntry, 3> patches{{
      {0, std::move(sec0First)},
      {1, std::move(sec1)},
      {0, std::move(sec0Last)}, // last patch for sectionY wins
  }};
  PatchResult patched = patchBlockSections(chunk.root, patches);
  require(patched.edited && patched.error.empty() &&
              patched.repackedSections == 2,
          "section patches deduplicate by sectionY and repack affected sections");
  DecodedChunk decoded = decodeChunkNbt(encodeChunkNbt(chunk.root));
  const auto &sec0 = *decoded.sections[0].blockStates;
  const auto &sec1Dec = *decoded.sections[1].blockStates;
  require(decoded.status == DecodeStatus::Ok &&
              sec0.palette[sec0.cell(0)].state == supported[15] &&
              sec0.palette[sec0.cell(1)].state == supported[17] &&
              sec1Dec.palette[sec1Dec.cell(7)].state == supported[0],
          "last section patch per sectionY wins cleanly");

  DecodedChunk rejected = decodeChunkNbt(bytes);
  const SectionBlockPatchEntry unknownSingle{
      0, BlockPalettedContainer(0xffffffffu)};
  PatchResult unknownPatch = patchBlockSections(
      rejected.root, std::span<const SectionBlockPatchEntry>(&unknownSingle, 1));
  require(!unknownPatch.edited &&
              unknownPatch.error == "unknown or unsupported block state",
          "unknown single-value state id is rejected instead of decaying to air");

  BlockPalettedContainer unknownPacked(supported[0].id());
  unknownPacked.set(2, 0xffffffffu, true);
  const std::array<SectionBlockPatchEntry, 2> atomicBadState{{
      {0, containerFromSection(*chunk.sections[0].blockStates)},
      {2, std::move(unknownPacked)},
  }};
  PatchResult atomicStateRes =
      patchBlockSections(rejected.root, atomicBadState);
  require(!atomicStateRes.edited &&
              atomicStateRes.error == "unknown or unsupported block state" &&
              encodeChunkNbt(rejected.root) == bytes,
          "invalid packed state in any entry aborts atomically without mutating root");

  const std::array<SectionBlockPatchEntry, 2> atomicOutOfBounds{{
      {0, std::move(sec0Last)},
      {-128, BlockPalettedContainer(supported[16].id())},
  }};
  PatchResult outOfBoundsPatch =
      patchBlockSections(rejected.root, atomicOutOfBounds);
  require(!outOfBoundsPatch.edited &&
              outOfBoundsPatch.error == "section Y is out of range" &&
              encodeChunkNbt(rejected.root) == bytes,
          "out-of-range section Y aborts atomically without mutating earlier sections");

  BlockPalettedContainer missingSec2(supported[0].id());
  missingSec2.set(0, supported[16].id(), true);
  const SectionBlockPatchEntry missing{2, std::move(missingSec2)};
  PatchResult missingPatch = patchBlockSections(
      rejected.root, std::span<const SectionBlockPatchEntry>(&missing, 1));
  require(missingPatch.edited && missingPatch.error.empty() &&
              missingPatch.repackedSections == 1,
          "section patch synthesizes a default air section when missing");
}

void testMovingPistonCodec() {
  nbt::RootTag root = chunkTemplate();
  const BlockState moving =
      Blocks::MOVING_PISTON.defaultState().with("facing", "east");
  BlockPalettedContainer sec0 = containerFromSection(
      *decodeChunkNbt(encodeChunkNbt(root)).sections[0].blockStates);
  sec0.set(255, moving.id(), true);
  const SectionBlockPatchEntry terrainPatch{0, std::move(sec0)};
  require(patchBlockSections(root, {&terrainPatch, 1}).edited,
          "moving piston codec terrain cell patches");
  const MovingPistonEntity piston{
      -1, 0, -1, Blocks::STONE.defaultState(), 5, 0.25f, true, false};
  std::string error;
  require(patchMovingPistonEntities(root, {&piston, 1}, error), error);
  const auto bytes = encodeChunkNbt(root);
  const DecodedChunk decoded = decodeChunkNbt(bytes);
  require(decoded.status == DecodeStatus::Ok &&
              !decoded.hasUnsupportedBlockEntities &&
              decoded.blockEntities.size() == 1 &&
              decoded.blockEntities[0].get("id") &&
              decoded.blockEntities[0].get("id")->asStringView() ==
                  "minecraft:piston",
          "unified decode keeps blockEntities alongside compact movingPistons");
  require(decoded.movingPistons.size() == 1 &&
              decoded.movingPistons[0].x == -1 &&
              decoded.movingPistons[0].y == 0 &&
              decoded.movingPistons[0].z == -1 &&
              decoded.movingPistons[0].movedState.name() ==
                  "minecraft:stone" &&
              decoded.movingPistons[0].facing == 5 &&
              decoded.movingPistons[0].progressO == 0.25f &&
              decoded.movingPistons[0].extending &&
              !decoded.movingPistons[0].source,
          "moving piston fields round-trip through progressO");

  nbt::RootTag missingPair = chunkTemplate();
  require(!patchMovingPistonEntities(missingPair, {&piston, 1}, error) &&
              error.find("terrain cells") != std::string::npos,
          "moving piston patch rejects a missing terrain counterpart");
  nbt::RootTag duplicateRoot = root;
  const std::array<MovingPistonEntity, 2> duplicate{piston, piston};
  require(!patchMovingPistonEntities(duplicateRoot, duplicate, error) &&
              error.find("duplicate") != std::string::npos,
          "moving piston patch rejects duplicate positions");
  MovingPistonEntity crossChunk = piston;
  crossChunk.x = 0;
  nbt::RootTag crossRoot = root;
  require(!patchMovingPistonEntities(
              crossRoot, std::span<const MovingPistonEntity>(&crossChunk, 1),
              error) &&
              error.find("outside its chunk") != std::string::npos,
          "moving piston patch rejects cross-chunk records");

  nbt::RootTag unknown = root;
  nbt::Tag &saved = unknown.value.get("block_entities")->asList()[0];
  add(saved, "unexpected", number(1, 1));
  const DecodedChunk rejected = decodeChunkNbt(encodeChunkNbt(unknown));
  require(rejected.status == DecodeStatus::Ok &&
              rejected.hasUnsupportedBlockEntities &&
              rejected.blockEntityError.find("unknown field") !=
                  std::string::npos,
          "unknown moving piston fields are rejected explicitly");

  nbt::RootTag packed = root;
  packed.value.get("block_entities")->asList()[0].put("keepPacked",
                                                      number(1, 1));
  const DecodedChunk rejectedPacked = decodeChunkNbt(encodeChunkNbt(packed));
  require(rejectedPacked.hasUnsupportedBlockEntities &&
              rejectedPacked.blockEntityError.find("keepPacked") !=
                  std::string::npos,
          "keepPacked moving pistons are rejected explicitly");

  nbt::RootTag components = root;
  add(*components.value.get("block_entities")->asList()[0].get("components"),
      "minecraft:custom", string("value"));
  const DecodedChunk rejectedComponents =
      decodeChunkNbt(encodeChunkNbt(components));
  require(rejectedComponents.hasUnsupportedBlockEntities &&
              rejectedComponents.blockEntityError.find("components") !=
                  std::string::npos,
          "nonempty moving piston components are rejected explicitly");

  nbt::RootTag extreme = chunkTemplate();
  extreme.value.put("xPos", number(3, std::numeric_limits<int>::max()));
  const DecodedChunk edgeDecode = decodeChunkNbt(encodeChunkNbt(extreme));
  std::string edgeSaveError;
  require(edgeDecode.status == DecodeStatus::Unsupported &&
              !validateChunkRootForSave(extreme, edgeSaveError) &&
              edgeDecode.detail.find("world bounds") != std::string::npos,
          "extreme chunk coordinates are rejected before coordinate scaling");
  nbt::RootTag extremePatch = chunkTemplate();
  extremePatch.value.put("zPos", number(3, std::numeric_limits<int>::min()));
  require(!patchMovingPistonEntities(extremePatch, {}, error) &&
              error.find("in-range") != std::string::npos,
          "moving piston patch rejects extreme chunk coordinates");
}

void testUnifiedBlockEntitiesCodec() {
  nbt::RootTag root = chunkTemplate();
  const BlockState moving =
      Blocks::MOVING_PISTON.defaultState().with("facing", "east");
  BlockPalettedContainer sec0 = containerFromSection(
      *decodeChunkNbt(encodeChunkNbt(root)).sections[0].blockStates);
  sec0.set(255, moving.id(), true);
  const SectionBlockPatchEntry movingPatch{0, std::move(sec0)};
  require(patchBlockSections(root, {&movingPatch, 1}).edited,
          "unified BE test moving_piston terrain cell patches");

  // 1. Chest with items + CustomName in extraNbt
  auto chest = std::make_shared<ChestBlockEntity>(Pos{-16, 64, -16}, false);
  chest->cachedState = Blocks::CHEST.defaultState();
  chest->setItem(0, itemStack("minecraft:redstone", 17));
  chest->setItem(26, itemStack("minecraft:diamond", 3));
  chest->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  add(*chest->extraNbt, "CustomName", string("{\"text\":\"Vault Chest\"}"));

  // 2. Hopper with items + TransferCooldown
  auto hopper = std::make_shared<HopperBlockEntity>(Pos{-15, 64, -16});
  hopper->cachedState = Blocks::HOPPER.defaultState();
  hopper->setItem(2, itemStack("minecraft:repeater", 5));
  hopper->cooldownTime = 6;

  // 3. Barrel
  auto barrel = std::make_shared<BarrelBlockEntity>(Pos{-14, 64, -16});
  barrel->cachedState = Blocks::BARREL.defaultState();
  barrel->setItem(4, itemStack("minecraft:comparator", 2));

  // 4. Dispenser
  auto dispenser = std::make_shared<DispenserBlockEntity>(Pos{-13, 64, -16}, false);
  dispenser->cachedState = Blocks::DISPENSER.defaultState();
  dispenser->setItem(1, itemStack("minecraft:tnt", 8));

  // 5. Comparator
  auto comp = std::make_shared<ComparatorBlockEntity>(
      Pos{-12, 64, -16}, Blocks::COMPARATOR.defaultState(), 13);

  // 6. Moving Piston matching movingEdit (sectionY=0, localIndex=255 -> (-1, 0, -1))
  auto piston = std::make_shared<PistonMovingBlockEntity>(
      Pos{-1, 0, -1}, Blocks::STONE.defaultState(), Direction::East, true, false,
      0.5f, 0.25f);

  // 7. UnknownBlockEntities: mob_spawner + sign with arbitrary nested NBT
  nbt::Tag spawnerRaw = nbt::Tag::makeCompound();
  add(spawnerRaw, "id", string("minecraft:mob_spawner"));
  add(spawnerRaw, "x", number(3, -11));
  add(spawnerRaw, "y", number(3, 64));
  add(spawnerRaw, "z", number(3, -16));
  add(spawnerRaw, "Delay", number(2, 120));
  nbt::Tag spawnData = nbt::Tag::makeCompound();
  nbt::Tag entityTag = nbt::Tag::makeCompound();
  add(entityTag, "id", string("minecraft:zombie"));
  add(spawnData, "entity", std::move(entityTag));
  add(spawnerRaw, "SpawnData", std::move(spawnData));
  auto spawner = std::make_shared<UnknownBlockEntity>(
      Pos{-11, 64, -16}, "minecraft:mob_spawner", spawnerRaw);

  nbt::Tag signRaw = nbt::Tag::makeCompound();
  add(signRaw, "id", string("minecraft:sign"));
  add(signRaw, "x", number(3, -10));
  add(signRaw, "y", number(3, 64));
  add(signRaw, "z", number(3, -16));
  add(signRaw, "is_waxed", number(1, 1));
  nbt::Tag frontText = nbt::Tag::makeCompound();
  add(frontText, "messages", list(8, {string("Line 1"), string("Line 2")}));
  add(signRaw, "front_text", std::move(frontText));
  auto sign = std::make_shared<UnknownBlockEntity>(
      Pos{-10, 64, -16}, "minecraft:sign", signRaw);

  const std::vector<nbt::Tag> encodedBeList = {
      saveBlockEntityWithId(*chest),     saveBlockEntityWithId(*hopper),
      saveBlockEntityWithId(*barrel),    saveBlockEntityWithId(*dispenser),
      saveBlockEntityWithId(*comp),      saveBlockEntityWithId(*piston),
      saveBlockEntityWithId(*spawner),   saveBlockEntityWithId(*sign),
  };

  std::string error;
  require(patchBlockEntities(root, encodedBeList, error), error);

  const auto bytes = encodeChunkNbt(root);
  const DecodedChunk decoded = decodeChunkNbt(bytes);
  require(decoded.status == DecodeStatus::Ok &&
              !decoded.hasUnsupportedBlockEntities &&
              decoded.blockEntities.size() == 8 &&
              decoded.movingPistons.size() == 1,
          "unified block_entities decode accepts all BE types lossless");

  auto loadedChest = blockEntityCast<ChestBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[0], Blocks::CHEST.defaultState()));
  require(loadedChest && loadedChest->pos == (Pos{-16, 64, -16}) &&
              loadedChest->getItem(0).id() == "minecraft:redstone" &&
              loadedChest->getItem(0).count == 17 &&
              loadedChest->getItem(26).id() == "minecraft:diamond" &&
              loadedChest->getItem(26).count == 3 &&
              loadedChest->extraNbt &&
              loadedChest->extraNbt->get("CustomName") &&
              loadedChest->extraNbt->get("CustomName")->asStringView() ==
                  "{\"text\":\"Vault Chest\"}",
          "chest items and CustomName round-trip");

  auto loadedHopper = blockEntityCast<HopperBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[1], Blocks::HOPPER.defaultState()));
  require(loadedHopper && loadedHopper->pos == (Pos{-15, 64, -16}) &&
              loadedHopper->getItem(2).id() == "minecraft:repeater" &&
              loadedHopper->getItem(2).count == 5 &&
              loadedHopper->cooldownTime == 6,
          "hopper items and TransferCooldown round-trip");

  auto loadedBarrel = blockEntityCast<BarrelBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[2], Blocks::BARREL.defaultState()));
  require(loadedBarrel && loadedBarrel->getItem(4).id() == "minecraft:comparator" &&
              loadedBarrel->getItem(4).count == 2,
          "barrel items round-trip");

  auto loadedDispenser = blockEntityCast<DispenserBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[3], Blocks::DISPENSER.defaultState()));
  require(loadedDispenser && loadedDispenser->getItem(1).id() == "minecraft:tnt" &&
              loadedDispenser->getItem(1).count == 8,
          "dispenser items round-trip");

  auto loadedComp = blockEntityCast<ComparatorBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[4], Blocks::COMPARATOR.defaultState()));
  require(loadedComp && loadedComp->outputSignal == 13,
          "comparator OutputSignal round-trips");

  auto loadedPiston = blockEntityCast<PistonMovingBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[5], Blocks::MOVING_PISTON.defaultState()));
  require(loadedPiston && loadedPiston->movedState.is(Blocks::STONE) &&
              loadedPiston->direction == Direction::East &&
              loadedPiston->progressO == 0.25f && loadedPiston->extending &&
              !loadedPiston->source,
          "moving piston round-trips through unified BE codec");

  // Batch 4：`minecraft:mob_spawner` 与 `minecraft:sign` 都已注册，
  // 不再落到 UnknownBlockEntity。嵌套复合标签（SpawnData / front_text）由骨架的
  // 具名槽位承载，仍然逐字段原样往返。
  auto loadedSpawner = blockEntityCast<SpawnerBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[6], Blocks::SPAWNER.defaultState()));
  require(loadedSpawner && loadedSpawner->type == BlockEntityType::MobSpawner &&
              loadedSpawner->spawnDelay == 120 &&
              loadedSpawner->spawnData &&
              loadedSpawner->spawnData->get("entity") &&
              loadedSpawner->spawnData->get("entity")->get("id") &&
              loadedSpawner->spawnData->get("entity")->get("id")->asStringView() ==
                  "minecraft:zombie",
          "mob_spawner nested NBT round-trips through SpawnerBlockEntity");

  // Batch 5：`minecraft:sign` 已是强类型 `SignBlockEntity`。夹具里的 `front_text` 只有
  // 2 行 messages，而 26.1 的 `SignText.LINES_CODEC` 用 `Util.fixedSize(input, 4)`
  // 强制恰好 4 行 —— 原版会因此让整个 Codec 失败并丢弃该方块实体。
  // 本实现的策略是「不丢数据」：形状不合法的 `front_text` 整棵存进 `rawFallback`，
  // 写盘时原样回写。所以这里断言的是**原样保留**，而不是被"修补"成 4 行。
  auto loadedSign = blockEntityCast<SignBlockEntity>(
      loadBlockEntityFromNbt(decoded.blockEntities[7],
                             Blocks::OAK_SIGN.defaultState()));
  require(loadedSign && loadedSign->type == BlockEntityType::Sign &&
              loadedSign->isWaxed &&
              loadedSign->frontText.rawFallback &&
              loadedSign->frontText.rawFallback->get("messages") &&
              loadedSign->frontText.rawFallback->get("messages")->asList().size() == 2,
          "sign NBT round-trips (malformed front_text kept verbatim)");
  // 写回时 `is_waxed` 与原始 `front_text` 一个字节都不变。
  const nbt::Tag resavedSign = saveBlockEntityWithId(*loadedSign);
  require(resavedSign.get("is_waxed") &&
              resavedSign.get("is_waxed")->asNumber() == 1 &&
              resavedSign.get("front_text") &&
              resavedSign.get("front_text")->get("messages") &&
              resavedSign.get("front_text")->get("messages")->asList().size() == 2,
          "sign malformed front_text is re-emitted verbatim");

  // Malformed entries lacking id/x/y/z must be rejected as Corrupt.
  nbt::RootTag missingCoordRoot = root;
  missingCoordRoot.value.get("block_entities")->asList()[0].erase("y");
  const DecodedChunk missingCoordDecoded =
      decodeChunkNbt(encodeChunkNbt(missingCoordRoot));
  require(missingCoordDecoded.status == DecodeStatus::Corrupt,
          "block entity missing y coordinate is rejected as Corrupt");

  nbt::RootTag missingIdRoot = root;
  missingIdRoot.value.get("block_entities")->asList()[0].erase("id");
  const DecodedChunk missingIdDecoded =
      decodeChunkNbt(encodeChunkNbt(missingIdRoot));
  require(missingIdDecoded.status == DecodeStatus::Corrupt,
          "block entity missing id is rejected as Corrupt");

  // patchBlockEntities rejects out-of-chunk coordinates without mutating root.
  nbt::RootTag badPatchRoot = root;
  nbt::Tag outOfChunk = saveBlockEntityWithId(*chest);
  outOfChunk.put("x", number(3, 0)); // chunk (-1,-1) owns [-16, -1]
  require(!patchBlockEntities(badPatchRoot, std::array{outOfChunk}, error) &&
              badPatchRoot.value.get("block_entities")->asList().size() == 8,
          "patchBlockEntities rejects out-of-chunk BE without mutating root");
}

void testChunkCodecAndEdit(const std::filesystem::path &scratch) {
  const nbt::RootTag original = chunkTemplate();
  const auto bytes = nbt::writeRoot(original);
  DecodedChunk decoded = decodeChunkNbt(bytes, {.retainRawBlockEntities = true});
  require(decoded.status == DecodeStatus::Ok, decoded.detail.c_str());
  require(encodeChunkNbt(decoded) == bytes,
          "covered full chunk fixture round-trips byte-identically");
  require(decoded.chunkX == -1 && decoded.chunkZ == -1 &&
              decoded.sections.size() == 2 &&
              decoded.blockTicks.size() == 1 &&
              decoded.fluidTicks.size() == 1 &&
              decoded.blockEntities.size() == 1,
          "FULL chunk core fields decode");
  require(decoded.blockTicks[0].priority == 3 &&
              decoded.fluidTicks[0].id == "minecraft:water",
          "tick codec parses and clamps priority");
  require(decoded.sections[0].blockStates &&
              decoded.sections[0].blockStates->cell(4094) == 15,
          "non-crossing palette words decode");

  const auto supported = supportedStates();
  EditResult noOp = setBlockState(decoded, 0, 0, supported[0]);
  require(!noOp.edited && noOp.error.empty(),
          "writing the current palette state is a semantic no-op");
  require(encodeChunkNbt(noOp.root) == bytes,
          "no-op edit leaves the NBT document byte-identical");
  require(noOp.root.value.get("isLightOn")->asNumber() == 1 &&
              noOp.root.value.get("Heightmaps")->asCompound().size() == 1,
          "no-op edit leaves derived light/heightmap state untouched");

  const BlockState editedState = supported[16];
  EditResult edit = setBlockState(decoded, 0, 0, editedState);
  require(edit.edited, edit.error.c_str());
  const auto editedBytes = encodeChunkNbt(edit.root);
  DecodedChunk changed = decodeChunkNbt(editedBytes, {.retainRawBlockEntities = true});
  const auto &changedBs = *changed.sections[0].blockStates;
  require(changed.status == DecodeStatus::Ok &&
              changedBs.palette[changedBs.cell(0)].state == editedState &&
              changedBs.palette[changedBs.cell(4094)].state == supported[15] &&
              changedBs.bitsPerEntry == 5,
          "palette growth repacks 4-bit contents into 5-bit storage");
  require(changed.root.value.get("isLightOn")->asNumber() == 0 &&
              changed.root.value.get("Heightmaps")->asCompound().empty(),
          "derived light/heightmap state is invalidated");
  const nbt::Tag &changedSection =
      changed.root.value.get("sections")->asList()[0];
  require(changed.root.value.get("unknown_compound") &&
              changed.root.value.get("unknown_empty")->listElementType() == 8 &&
              changed.root.value.get("structures") &&
              changedSection.get("biomes") &&
              changedSection.get("biomes")
                      ->get("palette_empty_to_preserve")
                      ->listElementType() == 8 &&
              changedSection.get("BlockLight") &&
              changedSection.get("BlockLight")->asBytes().size() == 2048,
          "unrecognized and unedited chunk fields remain present");
  require(!changed.blockEntities.empty() &&
              changed.blockEntities[0].get("id")->asStringView() ==
                  "minecraft:chest",
          "raw block entity tags are retained");
  const nbt::Tag &originalUntouched =
      original.value.get("sections")->asList()[1];
  const nbt::Tag &changedUntouched =
      changed.root.value.get("sections")->asList()[1];
  auto encodeSection = [](const nbt::Tag &tag) {
    nbt::RootTag wrapper{"section", nbt::Tag::makeCompound()};
    add(wrapper.value, "value", tag);
    return nbt::writeRoot(wrapper);
  };
  require(encodeSection(originalUntouched) ==
              encodeSection(changedUntouched) &&
              changedUntouched.get("Y")->asNumber() == 1 &&
              changedUntouched.get("SkyLight")->asBytes()[123] == 17,
          "unedited section, including unknown fields and raw sky light, "
          "is byte-identical after an edit elsewhere");
  const auto cppEdited = scratch / "cpp-edited";
  (void)region::writeChunkNbt(cppEdited, -1, -1, editedBytes, 600);


  nbt::RootTag bad = original;
  bad.value.put("xPos", number(3, 2));
  const auto badRegion = scratch / "bad-coordinates";
  std::filesystem::create_directories(badRegion);
  (void)region::writeChunkNbt(badRegion, -1, -1,
                              nbt::writeRoot(bad), 500);
  require(decodeChunkAt(badRegion, -1, -1).status == DecodeStatus::Corrupt,
          "xPos mismatch against the requested region slot is rejected");

  nbt::RootTag wrongVersion = original;
  wrongVersion.value.put("DataVersion", number(3, 4787));
  require(decodeChunkNbt(nbt::writeRoot(wrongVersion)).status ==
              DecodeStatus::Unsupported,
          "non-4786 chunk is explicitly unsupported");
  nbt::RootTag nonFull = original;
  nonFull.value.put("Status", string("minecraft:features"));
  require(decodeChunkNbt(nbt::writeRoot(nonFull)).status ==
              DecodeStatus::Unsupported,
          "non-FULL chunk is explicitly unsupported");

  nbt::RootTag unsupported = original;
  nbt::Tag *palette = unsupported.value.get("sections")->asList()[0]
                          .get("block_states")
                          ->get("palette");
  palette->asList()[0].put("Name", string("example:unknown_block"));
  require(decodeChunkNbt(nbt::writeRoot(unsupported)).status ==
              DecodeStatus::Unsupported,
          "unknown palette block is explicitly unsupported");
  nbt::RootTag supportedStatue = original;
  auto *pending = supportedStatue.value.get("sections")->asList()[0]
                      .get("block_states")->get("palette");
  pending->asList()[0] = paletteEntry(Blocks::COPPER_GOLEM_STATUE.defaultState());
  require(decodeChunkNbt(nbt::writeRoot(supportedStatue)).status ==
              DecodeStatus::Ok,
          "all 1,168 vanilla blocks including copper_golem_statue are accepted for writeback");

  nbt::RootTag badProperties = original;
  nbt::Tag *badPalette = badProperties.value.get("sections")->asList()[0]
                             .get("block_states")
                             ->get("palette");
  nbt::Tag invalidProperties = nbt::Tag::makeCompound();
  add(invalidProperties, "not_a_stone_property", string("true"));
  badPalette->asList()[0].put("Properties", std::move(invalidProperties));
  require(decodeChunkNbt(nbt::writeRoot(badProperties)).status ==
              DecodeStatus::Unsupported,
          "known block with a non-schema palette state is unsupported");

  nbt::RootTag oversized = original;
  nbt::Tag *oversizedPalette = oversized.value.get("sections")->asList()[0]
                                   .get("block_states")
                                   ->get("palette");
  oversizedPalette->asList().resize(4097, paletteEntry(supported[0]));
  DecodedChunk oversizedDecoded =
      decodeChunkNbt(nbt::writeRoot(oversized));
  require(oversizedDecoded.status == DecodeStatus::Corrupt &&
              oversizedDecoded.detail.find("exceeds 4096") !=
                  std::string::npos,
          "palette with more than 4096 entries is rejected");

  const BlockState nonSchema("minecraft:stone",
                             {{"not_a_stone_property", "true"}});
  EditResult invalidTarget = setBlockState(decoded, 0, 0, nonSchema);
  require(!invalidTarget.edited && !invalidTarget.error.empty(),
          "edit target must be a registered schema state");

  // Validate patchChunkLight round-trip, padding sections, all-zero omission,
  // and clearing on isLightOn=false.
  nbt::RootTag lightRoot = original;
  ChunkLightPatch patch;
  patch.isLightOn = true;
  SectionLightPatch padBelow;
  padBelow.y = -5;
  padBelow.blockLight.emplace().fill(0);
  padBelow.blockLight->at(17) = 0x5A;
  SectionLightPatch sec0;
  sec0.y = 0;
  sec0.blockLight.emplace().fill(0); // All zero: must be omitted from NBT
  sec0.skyLight.emplace().fill(0xFF);
  SectionLightPatch padAbove;
  padAbove.y = 20;
  padAbove.skyLight.emplace().fill(0xEE);
  patch.sections = {padBelow, sec0, padAbove};

  std::string lightError;
  require(patchChunkLight(lightRoot, patch, lightError),
          "patchChunkLight succeeds: " + lightError);
  DecodedChunk lightDecoded = decodeChunkNbt(encodeChunkNbt(lightRoot));
  require(lightDecoded.status == DecodeStatus::Ok && lightDecoded.isLightOn,
          "decoded chunk reports isLightOn=true");
  auto findSection = [&](std::int8_t y) -> const Section * {
    for (const Section &s : lightDecoded.sections) {
      if (s.y == y)
        return &s;
    }
    return nullptr;
  };
  const Section *decBelow = findSection(-5);
  const Section *dec0 = findSection(0);
  const Section *decAbove = findSection(20);
  require(decBelow && decBelow->blockLight &&
              decBelow->blockLight->at(17) == 0x5A && !decBelow->skyLight,
          "padding light section Y=-5 preserves non-zero BlockLight");
  require(dec0 && !dec0->blockLight && dec0->skyLight &&
              dec0->skyLight->at(2047) == 0xFF,
          "section 0 omits all-zero BlockLight and preserves SkyLight");
  require(decAbove && !decAbove->blockLight && decAbove->skyLight &&
              decAbove->skyLight->at(0) == 0xEE,
          "padding light section Y=20 preserves SkyLight");

  // Duplicate Y must fail without mutating.
  ChunkLightPatch dupPatch = patch;
  dupPatch.sections.push_back(padBelow);
  require(!patchChunkLight(lightRoot, dupPatch, lightError),
          "duplicate light section Y is rejected");

  // isLightOn=false clears stale light layers and prunes light-only sections.
  ChunkLightPatch offPatch;
  offPatch.isLightOn = false;
  require(patchChunkLight(lightRoot, offPatch, lightError),
          "patchChunkLight(isLightOn=false) succeeds: " + lightError);
  DecodedChunk offDecoded = decodeChunkNbt(encodeChunkNbt(lightRoot));
  require(offDecoded.status == DecodeStatus::Ok && !offDecoded.isLightOn,
          "decoded chunk reports isLightOn=false");
  for (const Section &s : offDecoded.sections) {
    require(!s.blockLight && !s.skyLight,
            "isLightOn=false clears stale BlockLight and SkyLight");
    require(s.y != -5 && s.y != 20,
            "isLightOn=false prunes empty light-only padding sections");
  }

  // Bad nibble array length must be rejected as Corrupt.
  nbt::RootTag badLight = original;
  badLight.value.get("sections")
      ->asList()[0]
      .get("BlockLight")
      ->asBytes()
      .resize(2047);
  require(decodeChunkNbt(nbt::writeRoot(badLight)).status ==
              DecodeStatus::Corrupt,
          "BlockLight length != 2048 is rejected as Corrupt");
}
DecodedChunk testRealFixture(const std::filesystem::path &regionDirectory) {
  std::size_t missing = 0, nonFull = 0, unsupported = 0, corrupt = 0;
  std::string lastDetail;
  for (int chunkX = -32; chunkX < 32; ++chunkX) {
    for (int chunkZ = -32; chunkZ < 32; ++chunkZ) {
      const region::ReadResult raw =
          region::readChunkNbt(regionDirectory, chunkX, chunkZ);
      if (!raw) {
        if (raw.status == region::ReadStatus::Missing)
          ++missing;
        else
          ++corrupt;
        continue;
      }
      DecodedChunk candidate = decodeChunkNbt(raw.nbt);
      if (candidate.status == DecodeStatus::Ok) {
        if (candidate.chunkX != chunkX || candidate.chunkZ != chunkZ)
          throw std::runtime_error("real chunk coordinates disagree with region slot");
        require(encodeChunkNbt(candidate) == raw.nbt,
                "real 26.1 FULL raw NBT round-trips byte-identically");
        std::cout << "real_26_1_chunk=" << chunkX << "," << chunkZ
                  << " sections=" << candidate.sections.size()
                  << " block_ticks=" << candidate.blockTicks.size()
                  << " fluid_ticks=" << candidate.fluidTicks.size() << "\n";
        return candidate;
      }
      if (candidate.status == DecodeStatus::Unsupported) {
        if (candidate.detail.find("not full") != std::string::npos)
          ++nonFull;
        else
          ++unsupported;
      } else {
        ++corrupt;
      }
      lastDetail = candidate.detail;
    }
  }
  throw std::runtime_error(
      "official 26.1 fixture has no supported FULL chunk; missing=" +
      std::to_string(missing) + " nonfull=" + std::to_string(nonFull) +
      " unsupported=" + std::to_string(unsupported) +
      " corrupt=" + std::to_string(corrupt) + " last=" + lastDetail);
}

void testPalettePruningAndBlendingData() {
  const auto supported = supportedStates();

  // 1. S4C-P0-4: A section with 4096 palette entries where only 2 states are
  // actually referenced must prune unused entries on save instead of failing
  // with "palette would exceed 4096 entries".
  nbt::RootTag root = chunkTemplate();
  {
    nbt::Tag &sec0 = root.value.get("sections")->asList()[0];
    nbt::Tag *states = sec0.get("block_states");
    std::vector<nbt::Tag> bloatedPalette;
    bloatedPalette.reserve(4096);
    bloatedPalette.push_back(paletteEntry(supported[0]));
    bloatedPalette.push_back(paletteEntry(supported[1]));
    for (std::size_t i = 2; i < 4096; ++i) {
      bloatedPalette.push_back(
          paletteEntry(supported[2 + (i % (supported.size() - 4))]));
    }
    states->put("palette", list(10, std::move(bloatedPalette)));
    std::vector<std::uint16_t> cells(4096, 0);
    cells[10] = 1;
    states->put("data", nbt::Tag::makeLongArray(packedData(cells, 12)));
  }

  // Also attach blending_data to verify decode + save-patch preservation.
  {
    nbt::Tag blending = nbt::Tag::makeCompound();
    blending.put("min_section", number(3, -4));
    blending.put("max_section", number(3, 20));
    root.value.put("blending_data", std::move(blending));
  }

  DecodedChunk decoded = decodeChunkNbt(nbt::writeRoot(root));
  require(decoded.status == DecodeStatus::Ok,
          "4096-entry bloated palette chunk decodes");
  require(decoded.blendingDataTag.has_value() &&
              decoded.blendingDataTag->isCompound() &&
              decoded.blendingDataTag->get("min_section")->asNumber() == -4 &&
              decoded.blendingDataTag->get("max_section")->asNumber() == 20,
          "DecodedChunk::blendingDataTag populated from root blending_data");

  // Patch cell 0 to a state not in indices 0..1, and also bloat+overwrite cells 50..150
  // without compact() -> patchBlockSections must prune unused entries to 3 (4-bit)!
  BlockPalettedContainer sec0Container =
      containerFromSection(*decoded.sections[0].blockStates);
  for (std::size_t i = 0; i < 16; ++i)
    sec0Container.set(50 + i, supported[2 + (i % (supported.size() - 4))].id(), true);
  for (std::size_t i = 0; i < 16; ++i)
    sec0Container.set(50 + i, supported[0].id(), true);
  sec0Container.set(0, supported[supported.size() - 1].id(), true);
  const SectionBlockPatchEntry newPatch{0, std::move(sec0Container)};
  PatchResult patched = patchBlockSections(
      decoded.root, std::span<const SectionBlockPatchEntry>(&newPatch, 1));
  require(patched.edited && patched.error.empty() && patched.repackedSections == 1,
          "S4C-P0-4: edit on 4096-entry palette with unused entries succeeds: " +
              patched.error);
  DecodedChunk afterPrune = decodeChunkNbt(encodeChunkNbt(decoded.root));
  require(afterPrune.status == DecodeStatus::Ok,
          "pruned chunk re-decodes cleanly");
  const auto &bs = *afterPrune.sections[0].blockStates;
  require(bs.palette.size() == 3 && bs.bitsPerEntry == 4 &&
              bs.palette[bs.cell(0)].state == supported[supported.size() - 1] &&
              bs.palette[bs.cell(10)].state == supported[1] &&
              bs.palette[bs.cell(100)].state == supported[0],
          "S4C-P0-4: unused palette entries pruned to 3 live states (4-bit)");
  require(afterPrune.blendingDataTag.has_value() &&
              afterPrune.blendingDataTag->get("min_section")->asNumber() == -4 &&
              afterPrune.blendingDataTag->get("max_section")->asNumber() == 20,
          "blending_data preserved across incremental save patching");

  // 2. Collapsing a section back to a single distinct state drops `data` (bits=0).
  BlockPalettedContainer collapseContainer =
      containerFromSection(*afterPrune.sections[0].blockStates);
  collapseContainer.set(0, supported[0].id(), true);
  collapseContainer.set(10, supported[0].id(), true);
  const SectionBlockPatchEntry collapsePatch{0, std::move(collapseContainer)};
  PatchResult collapsed = patchBlockSections(
      afterPrune.root, std::span<const SectionBlockPatchEntry>(&collapsePatch, 1));
  require(collapsed.edited && collapsed.error.empty(),
          "collapsing section to single state succeeds");
  const nbt::Tag &sec0States =
      *afterPrune.root.value.get("sections")->asList()[0].get("block_states");
  require(sec0States.get("palette")->asList().size() == 1 &&
              sec0States.get("data") == nullptr,
          "S4C-P0-4: single-value section drops data array (bitsPerEntry=0)");
  DecodedChunk afterCollapse = decodeChunkNbt(encodeChunkNbt(afterPrune.root));
  require(afterCollapse.status == DecodeStatus::Ok &&
              afterCollapse.sections[0].blockStates->bitsPerEntry == 0 &&
              afterCollapse.sections[0].blockStates->palette.size() == 1 &&
              afterCollapse.sections[0].blockStates->palette[0].state ==
                  supported[0],
          "collapsed single-value section decodes cleanly");
}

} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2 || argc == 3,
            "terrain_codec_tests needs scratch [official region dir]");
    const std::filesystem::path scratch(argv[1]);
    std::filesystem::remove_all(scratch);
    std::filesystem::create_directories(scratch);
    testNbtBoundaryRoundTrip();
    testOptionalBlockStateExtensions();
    testInPlaceBatchEdits();
    testSectionPatchBatchValidationAndAtomicity();
    testSavedTickPatch();
    testMovingPistonCodec();
    testUnifiedBlockEntitiesCodec();
    testChunkCodecAndEdit(scratch);
    testPalettePruningAndBlendingData();
    if (argc == 3)
      (void)testRealFixture(argv[2]);
    std::cout << "terrain codec tests passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "terrain codec test failure: " << error.what() << '\n';
    return 1;
  }
}
