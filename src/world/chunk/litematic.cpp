#include "tuff/world/chunk/litematic.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>

namespace tuff {
namespace {
int chunkCoord(int coordinate) {
  int result = coordinate / 16;
  return coordinate % 16 < 0 ? result - 1 : result;
}
const nbt::Tag &required(const nbt::Tag &tag, const char *key, int type) {
  const auto *value = tag.get(key);
  if (!value || value->type() != type)
    throw nbt::Error(std::string("invalid litematic tag: ") + key);
  return *value;
}
std::int64_t numeric(const nbt::Tag &tag, const char *key) {
  const auto *value = tag.get(key);
  if (!value || !value->isInteger())
    throw nbt::Error(std::string("invalid litematic integer: ") + key);
  return value->asNumber();
}
int bounded(std::int64_t value, int lo, int hi) {
  if (value < lo || value > hi)
    throw nbt::Error("litematic coordinate or size outside supported bounds");
  return static_cast<int>(value);
}
Pos vector(const nbt::Tag &tag) {
  return {bounded(numeric(tag, "x"), -30000000, 30000000),
          bounded(numeric(tag, "y"), -30000000, 30000000),
          bounded(numeric(tag, "z"), -30000000, 30000000)};
}
Pos add(Pos a, Pos b, const LitematicOptions &options) {
  return {bounded(std::int64_t(a.x) + b.x, -29999984, 29999983),
          bounded(std::int64_t(a.y) + b.y, options.minY, options.maxY - 1),
          bounded(std::int64_t(a.z) + b.z, -29999984, 29999983)};
}
nbt::Tag integerTag(int value) {
  return nbt::Tag::makeInt(value);
}
bool anvil(const std::string &id) {
  return id == "minecraft:anvil" || id == "minecraft:chipped_anvil" ||
         id == "minecraft:damaged_anvil";
}
const std::vector<nbt::Tag> &list(const nbt::Tag &tag, const char *key) {
  static const std::vector<nbt::Tag> empty;
  const auto *value = tag.get(key);
  if (!value)
    return empty;
  if (!value->isList())
    throw nbt::Error("invalid litematic list");
  for (const auto &entry : value->asList())
    if (!entry.isCompound())
      throw nbt::Error("litematic list needs compounds");
  return value->asList();
}
BlockState state(const nbt::Tag &tag) {
  const auto id = required(tag, "Name", 8).asString();
  std::map<std::string, std::string> properties;
  if (const auto *props = tag.get("Properties")) {
    if (!props->isCompound())
      throw nbt::Error("invalid state Properties");
    for (const auto &[key, value] : props->asCompound()) {
      if (!value.isString())
        throw nbt::Error("invalid state property value");
      properties.emplace(key, value.asStringView());
    }
  }
  return properties.empty() ? defaultState(id) : BlockState(id, std::move(properties));
}
} // namespace

LitematicImport loadLitematic(const nbt::Tag &root,
                              const LitematicOptions &options) {
  if (!root.isCompound())
    throw nbt::Error("litematic root must be a compound");
  const auto version = numeric(root, "Version");
  // LitematicaSchematic.readSubRegionsFromNBT uses the same region coordinates,
  // palette and compact cross-long storage for v6/v7. Entity/block-entity data
  // still follows the explicit supported-field checks below, without DataFixer.
  if ((version != 6 && version != 7) || numeric(root, "SubVersion") != 1)
    throw nbt::Error("only litematic version 6/7, subversion 1 is supported");
  if (options.minY >= options.maxY)
    throw nbt::Error("invalid litematic world height");
  LitematicImport result;
  result.world.minY = options.minY;
  result.world.maxY = options.maxY;
  result.sourceDataVersion = bounded(numeric(root, "MinecraftDataVersion"), 0,
                                     std::numeric_limits<int>::max());
  // Do not interpret an arbitrary generator DataVersion as 26.1 save data.
  // This loader handles the explicit schematic schema and validates used
  // states;
  // TODO: general vanilla DataFixer conversion for older schematic/entity data.
  const auto &regions = required(root, "Regions", 10).asCompound();
  if (regions.empty() || regions.size() > 8192)
    throw nbt::Error("invalid litematic region count");
  struct Box {
    Pos lo, hi;
  };
  std::vector<Box> boxes;
  boxes.reserve(regions.size());
  std::uint64_t totalVolume = 0;
  for (const auto &[name, region] : regions) {
    (void)name;
    if (!region.isCompound())
      throw nbt::Error("invalid litematic region");
    const auto origin = vector(required(region, "Position", 10));
    auto signedSize = vector(required(region, "Size", 10));
    Pos size{std::abs(signedSize.x), std::abs(signedSize.y),
             std::abs(signedSize.z)};
    if (!size.x || !size.y || !size.z)
      throw nbt::Error("empty litematic region");
    if (size.x > 65536 || size.y > 65536 || size.z > 65536)
      throw nbt::Error("litematic region axis limit exceeded");
    const std::uint64_t volume = std::uint64_t(size.x) * size.y * size.z;
    totalVolume += volume;
    if (volume > 64000000 || totalVolume > 64000000)
      throw nbt::Error("litematic decoded volume limit exceeded");
    Pos relativeMin{origin.x + std::min(0, signedSize.x + 1),
                    origin.y + std::min(0, signedSize.y + 1),
                    origin.z + std::min(0, signedSize.z + 1)};
    const Pos lo = add(relativeMin, options.offset, options);
    const Pos last = add(lo, {size.x - 1, size.y - 1, size.z - 1}, options);
    const Pos hi{last.x + 1, last.y + 1, last.z + 1};
    for (const auto &box : boxes)
      if (lo.x < box.hi.x && hi.x > box.lo.x && lo.y < box.hi.y &&
          hi.y > box.lo.y && lo.z < box.hi.z && hi.z > box.lo.z)
        throw nbt::Error(
            "overlapping litematic regions need explicit paste order");
    boxes.push_back({lo, hi});
    if (result.regionCount++ == 0) {
      result.min = lo;
      result.maxExclusive = hi;
    } else {
      result.min = {std::min(result.min.x, lo.x), std::min(result.min.y, lo.y),
                    std::min(result.min.z, lo.z)};
      result.maxExclusive = {std::max(result.maxExclusive.x, hi.x),
                             std::max(result.maxExclusive.y, hi.y),
                             std::max(result.maxExclusive.z, hi.z)};
    }
    const auto &paletteTag = required(region, "BlockStatePalette", 9).asList();
    if (paletteTag.empty() || paletteTag.size() > 65536)
      throw nbt::Error("invalid litematic palette");
    std::vector<BlockState> palette;
    for (const auto &entry : paletteTag)
      palette.push_back(state(entry));
    const auto bits =
        std::max(2, int(std::bit_width(unsigned(palette.size() - 1))));
    const auto &words = required(region, "BlockStates", 12).asLongs();
    if (words.size() != (volume * bits + 63) / 64)
      throw nbt::Error("invalid litematic packed array length");
    const std::uint64_t mask = (std::uint64_t{1} << bits) - 1;
    std::vector<bool> checked(palette.size(), false);
    std::vector<bool> unsubstituted(palette.size(), false);
    std::map<std::string, std::size_t> substituted;
    for (std::uint64_t index = 0; index < volume; ++index) {
      const auto bit = index * bits, word = bit / 64, shift = bit % 64;
      auto id = std::uint64_t(words[word]) >> shift;
      if (shift + bits > 64)
        id |= std::uint64_t(words[word + 1]) << (64 - shift);
      id &= mask;
      if (id >= palette.size())
        throw nbt::Error("invalid litematic palette index");
      auto block = palette[id];
      if (block.block().isSign()) {
        ++result.skippedSigns;
        continue;
      }
      if (anvil(block.name())) {
        ++result.replacedAnvils;
        block = defaultState("obsidian");
      }
      if (!checked[id]) {
        unsubstituted[id] = !isSupportedBlock(block.name()) || isLiquidBlock(block);
        if (unsubstituted[id] && !options.substituteUnsupported)
          throw nbt::Error("unsupported schematic block: " + block.name());
        checked[id] = true;
        if (options.validateState && !unsubstituted[id])
          options.validateState(block);
      }
      if (unsubstituted[id]) {
        ++substituted[palette[id].name()];
        block = defaultState("smooth_stone");
      }
      if (block.isAir())
        continue;
      const Pos pos{lo.x + int(index % size.x),
                    lo.y + int(index / (std::uint64_t(size.x) * size.z)),
                    lo.z + int((index / size.x) % size.z)};
      result.world.blocks.emplace(pos, std::move(block));
    }
    for (const auto &[name, count] : substituted)
      result.substitutedBlocks[name] += count;
    for (auto entity : list(region, "Entities")) {
      const auto id = required(entity, "id", 8).asString();
      if (const auto *et = entityType(id); !et || !et->simulated) {
        if (!options.substituteUnsupported)
          throw nbt::Error("unsupported schematic entity: " + id);
        ++result.skippedUnsupportedEntities;
        continue;
      }
      if (entity.get("Passengers"))
        throw nbt::Error(
            "schematic passengers are not implemented"); // TODO: passengers.
      auto *position = entity.get("Pos");
      if (!position || !position->isList() || position->asList().size() != 3)
        throw nbt::Error("invalid schematic entity Pos");
      const double offsets[]{double(origin.x) + options.offset.x,
                             double(origin.y) + options.offset.y,
                             double(origin.z) + options.offset.z};
      auto &posList = position->asList();
      for (int axis = 0; axis < 3; ++axis) {
        auto &value = posList[axis];
        if (!value.isDouble() || !std::isfinite(value.asReal()))
          throw nbt::Error("invalid schematic entity coordinate");
        value.realRef() += offsets[axis];
      }
      if (std::abs(posList[0].asReal()) > 29999984 ||
          std::abs(posList[2].asReal()) > 29999984 ||
          posList[1].asReal() < options.minY ||
          posList[1].asReal() >= options.maxY)
        throw nbt::Error("schematic entity outside world bounds");
      // Structure instances must not inherit repeated template UUIDs. Identity
      // is unique within this fresh world; simple entities do not expose UUIDs.
      const auto serial = ++result.regeneratedEntityUuids;
      entity.put("UUID",
                 nbt::Tag::makeIntArray({0x4c495445, 0x4d415449, 0x43505000,
                                         static_cast<int>(serial)}));
      result.world.entities.push_back(std::move(entity));
    }
    for (auto entity : list(region, "TileEntities")) {
      const auto id = required(entity, "id", 8).asString();
      if (id == "minecraft:sign" || id == "minecraft:hanging_sign") {
        ++result.skippedSignBlockEntities;
        continue;
      }
      const BlockEntityType beType = blockEntityTypeById(id);
      if (beType != BlockEntityType::Piston &&
          !isContainerBlockEntityType(beType)) {
        if (!options.substituteUnsupported)
          throw nbt::Error("unsupported schematic block entity: " + id);
        ++result.skippedUnsupportedBlockEntities;
        continue;
      }
      const Pos pos = add(lo, vector(entity), options);
      entity.put("x", integerTag(pos.x));
      entity.put("y", integerTag(pos.y));
      entity.put("z", integerTag(pos.z));
      if (id == "minecraft:piston") {
        const auto moved = state(required(entity, "blockState", 10));
        if (!isSupportedBlock(moved.name()))
          throw nbt::Error("unsupported moving schematic block");
        if (options.validateState)
          options.validateState(moved);
      }
      result.world.blockEntities.push_back(std::move(entity));
    }
    for (const auto &tick : list(region, "PendingBlockTicks")) {
      const auto pos = add(lo, vector(tick), options);
      const auto type = required(tick, "Block", 8).asString();
      if (!isSupportedBlock(type)) {
        if (!options.substituteUnsupported)
          throw nbt::Error("unsupported schematic tick");
        ++result.skippedUnsupportedBlockTicks[type];
        continue;
      }
      SavedTickData entry{
          pos, type,
          bounded(numeric(tick, "Time"), std::numeric_limits<int>::min(),
                  std::numeric_limits<int>::max()),
          bounded(numeric(tick, "Priority"), -3, 3), false, std::nullopt};
      // Litematica records subTickOrder on both families.
      if (tick.get("SubTick"))
        entry.subTick = numeric(tick, "SubTick");
      result.world.ticks.push_back(std::move(entry));
    }
    // PendingFluidTicks is NOT the PendingBlockTicks record with a different
    // value: Litematica writes the type under the key "Fluid" (it passes
    // "Fluid" as the tag name to writePendingTicksToData) and also records the
    // original ScheduledTick.subTickOrder as "SubTick"
    // (LitematicaSchematic.java:1442,1496-1498,2834).
    for (const auto &tick : list(region, "PendingFluidTicks")) {
      const auto pos = add(lo, vector(tick), options);
      const auto type = required(tick, "Fluid", 8).asString();
      const auto canonical =
          type.find(':') == std::string::npos ? "minecraft:" + type : type;
      if (FluidRef(canonical).empty()) {
        // Empty and unknown names stay distinguishable: an empty name is a
        // structurally invalid record, an unknown one is a projection using a
        // fluid this build does not implement.
        if (canonical == "minecraft:" || type.empty())
          throw nbt::Error("empty fluid name in PendingFluidTicks");
        if (!options.substituteUnsupported)
          throw nbt::Error("unsupported schematic fluid tick: " + canonical);
        // Never a silent drop: the caller sees exactly which fluids were
        // skipped, mirroring the entity and block-entity paths above.
        ++result.skippedUnsupportedFluidTicks[canonical];
        continue;
      }
      SavedTickData entry{
          pos, canonical,
          bounded(numeric(tick, "Time"), std::numeric_limits<int>::min(),
                  std::numeric_limits<int>::max()),
          bounded(numeric(tick, "Priority"), -3, 3), true, std::nullopt};
      // SubTick is optional in the format (it is read with a 0 default), but
      // when present it is the schematic's own ordering key and must survive
      // import rather than being replaced by the vanilla -N..-1 sequence.
      if (tick.get("SubTick"))
        entry.subTick = numeric(tick, "SubTick");
      result.world.ticks.push_back(std::move(entry));
    }
  }
  const auto minX = chunkCoord(result.min.x),
             maxX = chunkCoord(result.maxExclusive.x - 1);
  const auto minZ = chunkCoord(result.min.z),
             maxZ = chunkCoord(result.maxExclusive.z - 1);
  if (std::int64_t(maxX - minX + 1) * (maxZ - minZ + 1) > 16384)
    throw nbt::Error("schematic chunk bounding box limit exceeded");
  for (int x = minX; x <= maxX; ++x)
    for (int z = minZ; z <= maxZ; ++z)
      result.world.chunks.emplace_back(x, z);
  return result;
}

LitematicImport loadLitematic(const std::filesystem::path &path,
                              const LitematicOptions &options) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file || file.tellg() < 0 || file.tellg() > 128 * 1024 * 1024)
    throw nbt::Error("cannot read schematic or compressed file too large");
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.tellg()));
  file.seekg(0);
  if (!file.read(reinterpret_cast<char *>(bytes.data()), bytes.size()))
    throw nbt::Error("failed reading schematic");
  return loadLitematic(nbt::parse(nbt::decompress(bytes, 31)), options);
}
} // namespace tuff
