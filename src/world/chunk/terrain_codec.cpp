#include "tuff/world/chunk/terrain_codec.hpp"
#include "tuff/core/hash.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/chunk/paletted_container.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <bitset>
#include <limits>
#include <tuple>

namespace tuff::terrain {
namespace {

constexpr std::int32_t kDataVersion = 4786;
constexpr std::size_t kCells = 4096;
constexpr std::int32_t kMinChunkCoordinate = -1875000;
constexpr std::int32_t kMaxChunkCoordinate = 1874999;

struct BlockTupleHash {
  std::size_t operator()(const std::tuple<int, int, int> &p) const noexcept {
    const std::uint64_t x = static_cast<std::uint32_t>(std::get<0>(p));
    const std::uint64_t y = static_cast<std::uint32_t>(std::get<1>(p));
    const std::uint64_t z = static_cast<std::uint32_t>(std::get<2>(p));
    std::uint64_t h = (x << 32) | z;
    h ^= y * 0x9E3779B97F4A7C15ULL;
    h += 0x9E3779B97F4A7C15ULL;
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBULL;
    return static_cast<std::size_t>(h ^ (h >> 31));
  }
};

const nbt::Tag *field(const nbt::Tag &root, std::string_view key) {
  return root.get(key);
}
std::optional<int> integer(const nbt::Tag &root, std::string_view key) {
  const nbt::Tag *value = field(root, key);
  if (!value || !value->isInt())
    return std::nullopt;
  return static_cast<int>(value->asNumber());
}
std::string_view stringView(const nbt::Tag &root, std::string_view key) {
  const nbt::Tag *value = field(root, key);
  return value && value->isString() ? value->asStringView()
                                    : std::string_view{};
}
std::string stringValue(const nbt::Tag &root, std::string_view key) {
  return std::string(stringView(root, key));
}
bool parseSectionY(const nbt::Tag &section, std::int8_t &y) {
  const nbt::Tag *value = field(section, "Y");
  if (!value || !value->isByte())
    return false;
  y = static_cast<std::int8_t>(value->asNumber());
  return true;
}
std::optional<std::size_t> packedCell(std::size_t bits,
                                      std::span<const std::uint64_t> data,
                                      std::size_t index) {
  if (!bits || bits > 32 || data.empty())
    return std::nullopt;
  const std::size_t perLong = 64u / bits;
  if (index / perLong >= data.size())
    return std::nullopt;
  return static_cast<std::size_t>(
      bit_packer::unpackAt(data, index, static_cast<int>(bits)));
}
bool parseBlockStateFast(const nbt::Tag &tag, BlockState &outState,
                         std::string_view &outName, bool &outIsKnownBlock,
                         bool allowUnimplementedBlocks, bool *resolved,
                         bool *supported) {
  if (resolved)
    *resolved = false;
  if (supported)
    *supported = false;
  outState = {};
  outIsKnownBlock = false;
  if (!tag.isCompound())
    return false;
  outName = stringView(tag, "Name");
  if (outName.empty())
    return false;
  const nbt::Tag *properties = field(tag, "Properties");
  if (properties) {
    if (!properties->isCompound())
      return false;
    for (const auto &[name, value] : properties->asCompound()) {
      (void)name;
      if (!value.isString())
        return false;
    }
  }
  const Block *block = findBlockByName(outName);
  // Registry identity and state schemas may be present before simulation is
  // implemented. Do not make such chunks writable as if behavior were complete.
  // TODO: provide a read-only representation for unsupported block behavior.
  if (!block)
    return true;
  outIsKnownBlock = true;
  if (!allowUnimplementedBlocks && !block->supported())
    return true;
  std::uint32_t variant = block->stateDefinition().defaultVariant();
  if (properties) {
    for (const auto &[name, value] : properties->asCompound()) {
      if (!block->stateDefinition().with(variant, name, value.asStringView(),
                                         variant))
        return true;
    }
  }
  if (resolved)
    *resolved = true;
  if (supported)
    *supported = block->supported();
  outState = BlockState::fromId(block->firstState() + variant);
  return true;
}
bool parseBlockState(const nbt::Tag &tag, PaletteEntry &entry,
                     bool allowUnimplementedBlocks = false,
                     bool *resolved = nullptr) {
  std::string_view nameView;
  bool isKnownBlock = false;
  bool isResolved = false;
  bool isSupported = false;
  if (!parseBlockStateFast(tag, entry.state, nameView, isKnownBlock,
                           allowUnimplementedBlocks, &isResolved,
                           &isSupported)) {
    if (resolved)
      *resolved = false;
    return false;
  }
  if (resolved)
    *resolved = isResolved;
  entry.name = std::string(nameView);
  entry.supported = isSupported;
  entry.properties.clear();
  if (!isResolved) {
    if (const nbt::Tag *properties = field(tag, "Properties")) {
      for (const auto &[name, value] : properties->asCompound())
        entry.properties.emplace(name, value.asStringView());
    }
  }
  return true;
}
std::optional<PackedBlockStates>
parseBlockStates(const nbt::Tag &sectionTag, std::string &error,
                 bool &unsupportedBlock,
                 bool allowUnimplementedBlocks = false) {
  const nbt::Tag *container = field(sectionTag, "block_states");
  if (!container)
    return std::nullopt;
  if (!container->isCompound()) {
    error = "block_states is not a compound";
    return std::nullopt;
  }
  const nbt::Tag *palette = field(*container, "palette");
  if (!palette || !palette->isList() ||
      palette->listElementType() != 10 || palette->asList().empty()) {
    error = "block_states palette is invalid";
    return std::nullopt;
  }
  const auto &paletteList = palette->asList();
  PackedBlockStates result;
  if (paletteList.size() > 4096) {
    error = "block_states palette exceeds 4096 entries";
    return std::nullopt;
  }
  result.palette.reserve(paletteList.size());
  for (const nbt::Tag &entry : paletteList) {
    PaletteEntry decoded;
    bool resolved = false;
    if (!parseBlockState(entry, decoded, allowUnimplementedBlocks, &resolved)) {
      error = "block_states palette entry is invalid";
      return std::nullopt;
    }
    if (!resolved || (!allowUnimplementedBlocks && !decoded.supported)) {
      error = "unsupported block state: " + decoded.name;
      unsupportedBlock = true;
      return std::nullopt;
    }
    result.palette.push_back(std::move(decoded));
  }
  const nbt::Tag *storage = field(*container, "data");
  if (result.palette.size() == 1) {
    if (storage && (!storage->isLongArray() || !storage->asLongs().empty())) {
      error = "single palette has unexpected data";
      return std::nullopt;
    }
    result.bitsPerEntry = 0;
    return result;
  }
  if (!storage || !storage->isLongArray()) {
    error = "multi palette has no data";
    return std::nullopt;
  }
  const auto &storageLongs = storage->asLongs();
  unsigned bits = std::max(
      4u, static_cast<unsigned>(std::bit_width(result.palette.size() - 1)));
  if (bits > 32) {
    error = "palette bit width is unsupported";
    return std::nullopt;
  }
  const std::size_t perLong = 64 / bits;
  if (storageLongs.size() != (kCells + perLong - 1) / perLong) {
    error = "palette data length is invalid";
    return std::nullopt;
  }
  result.bitsPerEntry = static_cast<int>(bits);
  result.data.assign(storageLongs.begin(), storageLongs.end());
  for (std::size_t i = 0; i < kCells; ++i) {
    const auto value = packedCell(bits, result.data, i);
    if (!value || *value >= result.palette.size()) {
      error = "palette index is out of range";
      return std::nullopt;
    }
  }
  return result;
}

constexpr std::size_t kLightNibbleBytes = 2048;

bool isValidChunkStatusName(std::string_view name) {
  static constexpr std::array<std::string_view, 12> kShortNames{
      "empty",
      "structure_starts",
      "structure_references",
      "biomes",
      "noise",
      "surface",
      "carvers",
      "features",
      "initialize_light",
      "light",
      "spawn",
      "full",
  };
  std::string_view stripped = name;
  if (stripped.rfind("minecraft:", 0) == 0)
    stripped.remove_prefix(10);
  for (std::string_view s : kShortNames) {
    if (stripped == s)
      return true;
  }
  return false;
}

std::optional<PackedBiomes>
parseBiomes(const nbt::Tag &sectionTag, std::string &error) {
  const nbt::Tag *container = field(sectionTag, "biomes");
  if (!container)
    return std::nullopt;
  if (!container->isCompound()) {
    error = "biomes is not a compound";
    return std::nullopt;
  }
  const nbt::Tag *palette = field(*container, "palette");
  if (!palette)
    return std::nullopt;
  if (!palette->isList() || palette->asList().empty()) {
    error = "biomes palette is invalid";
    return std::nullopt;
  }
  const auto &paletteList = palette->asList();
  if (paletteList.size() > PackedBiomes::CellCount) {
    error = "biomes palette exceeds 64 entries";
    return std::nullopt;
  }
  PackedBiomes result;
  result.palette.reserve(paletteList.size());
  for (const nbt::Tag &entry : paletteList) {
    if (!entry.isString() || entry.asStringView().empty()) {
      error = "biomes palette entry is not a valid string";
      return std::nullopt;
    }
    result.palette.emplace_back(entry.asStringView());
  }
  const nbt::Tag *storage = field(*container, "data");
  if (result.palette.size() == 1) {
    if (storage && (!storage->isLongArray() || !storage->asLongs().empty())) {
      error = "single biome palette has unexpected data";
      return std::nullopt;
    }
    result.bitsPerEntry = 0;
    return result;
  }
  if (!storage || !storage->isLongArray()) {
    error = "multi biome palette has no data";
    return std::nullopt;
  }
  const auto &storageLongs = storage->asLongs();
  const unsigned bits =
      static_cast<unsigned>(std::bit_width(result.palette.size() - 1));
  const std::size_t perLong = 64 / bits;
  const std::size_t expectedLongs =
      (PackedBiomes::CellCount + perLong - 1) / perLong;
  if (storageLongs.size() != expectedLongs) {
    error = "biome palette data length is invalid";
    return std::nullopt;
  }
  result.bitsPerEntry = static_cast<int>(bits);
  result.data.assign(storageLongs.begin(), storageLongs.end());
  for (std::size_t i = 0; i < PackedBiomes::CellCount; ++i) {
    const auto value = packedCell(bits, result.data, i);
    if (!value || *value >= result.palette.size()) {
      error = "biome palette index is out of range";
      return std::nullopt;
    }
  }
  return result;
}

bool parseLightLayer(const nbt::Tag &sectionTag, std::string_view key,
                     std::optional<std::array<std::uint8_t, kLightNibbleBytes>> &out,
                     std::string &error) {
  out.reset();
  const nbt::Tag *tag = field(sectionTag, key);
  if (!tag)
    return true;
  if (!tag->isByteArray() || tag->asBytes().size() != kLightNibbleBytes) {
    error = std::string(key) + " is not a 2048-byte array";
    return false;
  }
  const auto &src = tag->asBytes();
  auto &arr = out.emplace();
  for (std::size_t i = 0; i < kLightNibbleBytes; ++i)
    arr[i] = static_cast<std::uint8_t>(src[i]);
  return true;
}

bool isAllZeroLight(const std::array<std::uint8_t, kLightNibbleBytes> &bytes) {
  for (std::uint8_t b : bytes) {
    if (b != 0)
      return false;
  }
  return true;
}

void setCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

void eraseCompoundField(nbt::Tag &compound, std::string_view key) {
  compound.erase(key);
}

nbt::Tag makeLightByteArrayTag(
    const std::array<std::uint8_t, kLightNibbleBytes> &bytes) {
  std::vector<std::int8_t> vec(kLightNibbleBytes);
  for (std::size_t i = 0; i < kLightNibbleBytes; ++i)
    vec[i] = static_cast<std::int8_t>(bytes[i]);
  return nbt::Tag::makeByteArray(std::move(vec));
}

bool parseMovingPistonEntity(const nbt::Tag &entry, int chunkX, int chunkZ,
                                MovingPistonEntity &out, bool &supported,
                                std::string &error) {
  supported = false;
  if (!entry.isCompound()) {
    error = "block entity is not a compound";
    return false;
  }
  const nbt::Tag *id = field(entry, "id");
  if (!id || !id->isString())
    return false;
  if (id->asStringView() != "minecraft:piston")
    return true;

  supported = true;
  const nbt::Tag *x = field(entry, "x");
  const nbt::Tag *y = field(entry, "y");
  const nbt::Tag *z = field(entry, "z");
  const nbt::Tag *state = field(entry, "blockState");
  const nbt::Tag *facing = field(entry, "facing");
  const nbt::Tag *progress = field(entry, "progress");
  const nbt::Tag *extending = field(entry, "extending");
  const nbt::Tag *source = field(entry, "source");
  if (!x || !x->isInt() || !y || !y->isInt() || !z || !z->isInt() ||
      !state || !state->isCompound() || !facing || !facing->isByte() ||
      !progress || !progress->isFloat() || !extending ||
      !extending->isByte() || !source || !source->isByte()) {
    error = "moving piston block entity is missing or has invalid fields";
    return false;
  }
  out.x = static_cast<int>(x->asNumber());
  out.y = static_cast<int>(y->asNumber());
  out.z = static_cast<int>(z->asNumber());
  if ((out.x >> 4) != chunkX || (out.z >> 4) != chunkZ) {
    error = "moving piston block entity is outside its chunk";
    return false;
  }
  std::string_view movedName;
  bool knownMoved = false;
  bool resolvedMoved = false;
  bool supportedMoved = false;
  if (!parseBlockStateFast(*state, out.movedState, movedName, knownMoved, false,
                           &resolvedMoved, &supportedMoved) ||
      !resolvedMoved || !supportedMoved) {
    error = "moving piston movedState is unknown or unsupported";
    return false;
  }
  const int facingValue = static_cast<int>(facing->asNumber());
  if (facingValue < 0 || facingValue > 5) {
    error = "moving piston facing is outside Direction legacy ids";
    return false;
  }
  out.facing = static_cast<std::uint8_t>(facingValue);
  if (!std::isfinite(progress->asReal())) {
    error = "moving piston progress is not finite";
    return false;
  }
  out.progressO = static_cast<float>(progress->asReal());
  if ((extending->asNumber() != 0 && extending->asNumber() != 1) ||
      (source->asNumber() != 0 && source->asNumber() != 1)) {
    error = "moving piston extending/source is not a boolean byte";
    return false;
  }
  out.extending = extending->asNumber() != 0;
  out.source = source->asNumber() != 0;
  if (const nbt::Tag *keepPacked = field(entry, "keepPacked")) {
    if (!keepPacked->isByte() || keepPacked->asNumber() != 0) {
      error = "keepPacked moving piston entities are unsupported";
      return false;
    }
  }
  if (const nbt::Tag *components = field(entry, "components")) {
    if (!components->isCompound() || !components->asCompound().empty()) {
      error = "moving piston components are unsupported";
      return false;
    }
  }
  static const phmap::flat_hash_set<std::string, AnkerlStringHash,
                                    std::equal_to<>>
      allowed{"id", "x", "y", "z", "keepPacked", "components",
              "blockState", "facing", "progress", "extending", "source"};
  for (const auto &[key, value] : entry.asCompound()) {
    (void)value;
    if (!allowed.contains(key)) {
      error = "moving piston block entity has unknown field: " + key;
      return false;
    }
  }
  return true;
}

phmap::flat_hash_set<std::tuple<int, int, int>, BlockTupleHash>
movingPistonTerrainCells(const std::vector<Section> &sections, int chunkX,
                         int chunkZ) {
  phmap::flat_hash_set<std::tuple<int, int, int>, BlockTupleHash> result;
  for (const Section &section : sections) {
    if (!section.blockStates)
      continue;
    bool hasMoving = false;
    for (const PaletteEntry &entry : section.blockStates->palette)
      hasMoving = hasMoving || entry.name == "minecraft:moving_piston";
    if (!hasMoving)
      continue;
    for (std::size_t cell = 0; cell < PackedBlockStates::CellCount; ++cell) {
      const std::size_t value = section.blockStates->cell(cell);
      if (value >= section.blockStates->palette.size() ||
          section.blockStates->palette[value].name !=
              "minecraft:moving_piston")
        continue;
      result.emplace(
          static_cast<int>(static_cast<std::int64_t>(chunkX) * 16 +
                           static_cast<int>(cell & 15)),
          static_cast<int>(section.y) * 16 +
              static_cast<int>((cell >> 8) & 15),
          static_cast<int>(static_cast<std::int64_t>(chunkZ) * 16 +
                           static_cast<int>((cell >> 4) & 15)));
    }
  }
  return result;
}

std::vector<SavedTick> parseTickList(const nbt::RootTag &root,
                                     std::string_view key, std::string &error) {
  std::vector<SavedTick> result;
  const nbt::Tag *list = field(root.value, key);
  if (!list)
    return result;
  if (!list->isList() ||
      (!list->asList().empty() && list->listElementType() != 10)) {
    error = std::string(key) + " is not a compound list";
    return {};
  }
  for (const nbt::Tag &tick : list->asList()) {
    const nbt::Tag *id = field(tick, "i");
    const nbt::Tag *x = field(tick, "x");
    const nbt::Tag *y = field(tick, "y");
    const nbt::Tag *z = field(tick, "z");
    const nbt::Tag *delay = field(tick, "t");
    const nbt::Tag *priority = field(tick, "p");
    if (!id || !id->isString() || !x || !x->isInt() || !y || !y->isInt() ||
        !z || !z->isInt() || !delay || !delay->isInt() || !priority ||
        !priority->isInt()) {
      error = std::string(key) + " contains an invalid tick";
      return {};
    }
    result.push_back(
        {id->asString(), static_cast<int>(x->asNumber()),
         static_cast<int>(y->asNumber()), static_cast<int>(z->asNumber()),
         static_cast<int>(delay->asNumber()),
         std::clamp(static_cast<int>(priority->asNumber()), -3, 3)});
  }
  return result;
}
nbt::Tag *mutableField(nbt::Tag &root, std::string_view key) {
  return root.get(key);
}
nbt::Tag *sectionAt(nbt::RootTag &root, std::int8_t y) {
  nbt::Tag *sections = mutableField(root.value, "sections");
  if (!sections || !sections->isList())
    return nullptr;
  for (nbt::Tag &section : sections->asList()) {
    std::int8_t found = 0;
    if (parseSectionY(section, found) && found == y)
      return &section;
  }
  return nullptr;
}
struct SectionPatchGroup {
  std::int8_t sectionY = 0;
  bool needsSectionSynthesis = false;
  bool needsBlockStatesSynthesis = false;
  bool needsWrite = false;
  nbt::Tag *section = nullptr;
  nbt::Tag *container = nullptr;
  nbt::Tag *palette = nullptr;
  nbt::Tag *data = nullptr;
  std::vector<std::size_t> editIndices;
  phmap::flat_hash_map<BlockState::Id, std::size_t> paletteIndex;
  std::vector<BlockState::Id> oldPaletteStateIds;
};

class EditView {
public:
  explicit EditView(std::span<const BlockEdit> edits) : expanded_(edits) {}
  explicit EditView(std::span<const CompactBlockEdit> edits)
      : compact_(edits) {}
  std::size_t size() const {
    return compact_.empty() ? expanded_.size() : compact_.size();
  }
  bool empty() const { return size() == 0; }
  std::int8_t sectionY(std::size_t i) const {
    return compact_.empty() ? expanded_[i].sectionY : compact_[i].sectionY;
  }
  std::uint16_t localIndex(std::size_t i) const {
    return compact_.empty() ? expanded_[i].localIndex
                            : compact_[i].localIndex;
  }
  BlockState state(std::size_t i) const {
    return compact_.empty() ? expanded_[i].state
                            : BlockState::fromId(compact_[i].stateId);
  }
  BlockState::Id stateId(std::size_t i) const {
    return compact_.empty() ? expanded_[i].state.id() : compact_[i].stateId;
  }
  bool compact() const { return !compact_.empty(); }
private:
  std::span<const BlockEdit> expanded_;
  std::span<const CompactBlockEdit> compact_;
};

unsigned bitsForPalette(std::size_t count) {
  return count <= 1
             ? 0
             : std::max(4u, static_cast<unsigned>(std::bit_width(count - 1)));
}

std::size_t longCountForBits(unsigned bits) {
  const std::size_t perLong = 64 / bits;
  return (kCells + perLong - 1) / perLong;
}

bool validateEditableRoot(const nbt::RootTag &root, std::string &error) {
  if (!root.value.isCompound()) {
    error = "chunk root is not a compound";
    return false;
  }
  const auto version = integer(root.value, "DataVersion");
  const auto x = integer(root.value, "xPos");
  const auto z = integer(root.value, "zPos");
  const std::string_view status = stringView(root.value, "Status");
  if (!version || *version != kDataVersion || !x || !z ||
      *x < kMinChunkCoordinate || *x > kMaxChunkCoordinate ||
      *z < kMinChunkCoordinate || *z > kMaxChunkCoordinate ||
      (status != "minecraft:full" && status != "full")) {
    error = "root is not a validated in-range 4786 FULL chunk";
    return false;
  }
  const nbt::Tag *sections = field(root.value, "sections");
  if (!sections || !sections->isList() ||
      sections->listElementType() != 10) {
    error = "sections is not a compound list";
    return false;
  }
  return true;
}

nbt::Tag makePaletteEntry(const BlockState &state) {
  nbt::Tag entry = nbt::Tag::makeCompound();
  entry.put("Name", nbt::Tag::makeString(state.nameView()));
  auto properties = state.properties();
  if (!properties.empty()) {
    nbt::Tag values = nbt::Tag::makeCompound();
    for (auto &[key, value] : properties) {
      values.put(key, nbt::Tag::makeString(value));
    }
    entry.put("Properties", std::move(values));
  }
  return entry;
}

std::vector<std::size_t>
selectedSectionEdits(const SectionPatchGroup &group, const EditView &edits) {
  std::vector<std::size_t> selected;
  std::bitset<kCells> seen;
  for (auto it = group.editIndices.rbegin(); it != group.editIndices.rend();
       ++it) {
    const std::uint16_t cell = edits.localIndex(*it);
    if (!seen.test(cell)) {
      seen.set(cell);
      selected.push_back(*it);
    }
  }
  std::reverse(selected.begin(), selected.end());
  return selected;
}

bool prepareSectionPatch(SectionPatchGroup &group, const EditView &edits,
                         std::string &error) {
  (void)edits;
  const auto &paletteList = group.palette->asList();
  if (paletteList.empty() || paletteList.size() > kCells) {
    error = "section block_states palette is invalid";
    return false;
  }
  group.paletteIndex.clear();
  group.oldPaletteStateIds.clear();
  group.oldPaletteStateIds.reserve(paletteList.size());
  for (std::size_t i = 0; i < paletteList.size(); ++i) {
    BlockState parsedState;
    std::string_view parsedName;
    bool isKnownBlock = false;
    // 世界生成区块可以包含“已注册但未实现模拟”的状态；补丁只需保留它们。
    // 未注册名称仍然拒绝。
    if (!parseBlockStateFast(paletteList[i], parsedState, parsedName,
                             isKnownBlock, /*allowUnimplementedBlocks=*/true,
                             nullptr, nullptr) ||
        !isKnownBlock) {
      error = "target section has an invalid or unknown palette state";
      return false;
    }
    group.oldPaletteStateIds.push_back(parsedState.id());
    group.paletteIndex.emplace(parsedState.id(), i);
  }

  const unsigned oldBits = bitsForPalette(paletteList.size());
  if (oldBits) {
    if (!group.data || !group.data->isLongArray() ||
        group.data->asLongs().size() != longCountForBits(oldBits)) {
      error = "existing palette data length is invalid";
      return false;
    }
    const auto &dataLongs = group.data->asLongs();
    const std::size_t perLong = 64 / oldBits;
    const std::uint64_t mask = (std::uint64_t{1} << oldBits) - 1;
    for (std::size_t i = 0; i < kCells; ++i) {
      const std::uint64_t word =
          static_cast<std::uint64_t>(dataLongs[i / perLong]);
      const auto value = static_cast<std::size_t>(
          (word >> ((i % perLong) * oldBits)) & mask);
      if (value >= paletteList.size()) {
        error = "existing palette index is out of range";
        return false;
      }
    }
  } else if (group.data &&
             (!group.data->isLongArray() || !group.data->asLongs().empty())) {
    error = "single palette has unexpected data";
    return false;
  }

  // After applying edits and pruning unreferenced palette entries on save
  // (matching Java 26.1 PalettedContainer.pack / reencodeContents), the final
  // palette size can never exceed kCells (4096).
  return true;
}

bool applySectionPatch(SectionPatchGroup &group, const EditView &edits,
                       std::size_t &changedCells, std::string &error) {
  auto &paletteList = group.palette->asList();
  const unsigned oldBits = bitsForPalette(paletteList.size());
  std::array<BlockState::Id, kCells> cellStates{};
  if (oldBits) {
    const auto &dataLongs = group.data->asLongs();
    const std::size_t perLong = 64 / oldBits;
    const std::uint64_t mask = (std::uint64_t{1} << oldBits) - 1;
    for (std::size_t i = 0; i < kCells; ++i) {
      const std::uint64_t word =
          static_cast<std::uint64_t>(dataLongs[i / perLong]);
      const auto value = static_cast<std::size_t>(
          (word >> ((i % perLong) * oldBits)) & mask);
      if (value >= paletteList.size()) {
        error = "existing palette index is out of range";
        return false;
      }
      cellStates[i] = group.oldPaletteStateIds[value];
    }
  } else {
    cellStates.fill(group.oldPaletteStateIds[0]);
  }

  const std::vector<std::size_t> selected =
      selectedSectionEdits(group, edits);

  std::size_t changed = 0;
  for (std::size_t editIndex : selected) {
    const std::uint16_t cell = edits.localIndex(editIndex);
    const BlockState::Id targetId = edits.stateId(editIndex);
    if (cellStates[cell] != targetId) {
      cellStates[cell] = targetId;
      ++changed;
    }
  }
  if (changed == 0)
    return true;

  // Rebuild palette from ONLY the distinct states referenced by the 4096 cells
  // (matching Java 26.1 PalettedContainer.java:228-274 pack + reencodeContents).
  phmap::flat_hash_map<BlockState::Id, std::uint16_t> newPaletteIndex;
  std::vector<nbt::Tag> newPalette;
  std::array<std::uint16_t, kCells> newCells{};
  BlockState::Id lastStateId = std::numeric_limits<BlockState::Id>::max();
  std::uint16_t lastNewIdx = 0;
  for (std::size_t i = 0; i < kCells; ++i) {
    const BlockState::Id sid = cellStates[i];
    if (sid != lastStateId) {
      lastStateId = sid;
      auto it = newPaletteIndex.find(sid);
      if (it == newPaletteIndex.end()) {
        const auto newIdx = static_cast<std::uint16_t>(newPalette.size());
        if (auto oldIt = group.paletteIndex.find(sid);
            oldIt != group.paletteIndex.end() &&
            oldIt->second < paletteList.size()) {
          newPalette.push_back(std::move(paletteList[oldIt->second]));
        } else {
          newPalette.push_back(makePaletteEntry(BlockState::fromId(sid)));
        }
        it = newPaletteIndex.emplace(sid, newIdx).first;
      }
      lastNewIdx = it->second;
    }
    newCells[i] = lastNewIdx;
  }

  paletteList = std::move(newPalette);

  const unsigned bits = bitsForPalette(paletteList.size());
  if (bits == 0) {
    group.container->erase("data");
    group.data = nullptr;
    changedCells += changed;
    return true;
  }
  if (!group.data) {
    group.container->put("data", nbt::Tag::makeLongArray());
    group.data = mutableField(*group.container, "data");
  } else if (!group.data->isLongArray()) {
    *group.data = nbt::Tag::makeLongArray();
  }
  auto &dataLongs = group.data->asLongs();
  dataLongs.assign(longCountForBits(bits), 0);
  const std::size_t perLong = 64 / bits;
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1;
  for (std::size_t i = 0; i < kCells; ++i) {
    auto &word = dataLongs[i / perLong];
    const std::size_t offset = (i % perLong) * bits;
    word = static_cast<std::int64_t>(
        (static_cast<std::uint64_t>(word) & ~(mask << offset)) |
        (static_cast<std::uint64_t>(newCells[i]) << offset));
  }
  changedCells += changed;
  return true;
}

bool validateSectionsReadOnly(const nbt::Tag &root, std::string &error,
                              bool allowRegisteredUnsupported) {
  const nbt::Tag *sections = field(root, "sections");
  if (!sections || !sections->isList() ||
      sections->listElementType() != 10) {
    error = "sections is not a compound list";
    return false;
  }
  phmap::flat_hash_set<int> sectionYs;
  for (const nbt::Tag &section : sections->asList()) {
    std::int8_t y = 0;
    if (!parseSectionY(section, y)) {
      error = "section Y is missing";
      return false;
    }
    if (!sectionYs.insert(y).second) {
      error = "duplicate section Y";
      return false;
    }
    std::optional<std::array<std::uint8_t, kLightNibbleBytes>> dummyLight;
    if (!parseLightLayer(section, "BlockLight", dummyLight, error) ||
        !parseLightLayer(section, "SkyLight", dummyLight, error)) {
      return false;
    }
    const nbt::Tag *container = field(section, "block_states");
    if (!container)
      continue;
    if (!container->isCompound()) {
      error = "block_states is not a compound";
      return false;
    }
    const nbt::Tag *palette = field(*container, "palette");
    if (!palette || !palette->isList() ||
        palette->listElementType() != 10 || palette->asList().empty()) {
      error = "block_states palette is invalid";
      return false;
    }
    const auto &paletteList = palette->asList();
    if (paletteList.size() > kCells) {
      error = "block_states palette exceeds 4096 entries";
      return false;
    }
    for (const nbt::Tag &entry : paletteList) {
      BlockState parsedState;
      std::string_view parsedName;
      bool isKnownBlock = false;
      bool isSupported = false;
      if (!parseBlockStateFast(entry, parsedState, parsedName, isKnownBlock,
                               allowRegisteredUnsupported, nullptr,
                               &isSupported)) {
        error = "block_states palette entry is invalid";
        return false;
      }
      if (allowRegisteredUnsupported) {
        // 只接受已注册名称；未注册方块仍然拒绝。
        if (!isKnownBlock) {
          error = "unknown block state: " + std::string(parsedName);
          return false;
        }
      } else if (!isSupported) {
        error = "unsupported block state: " + std::string(parsedName);
        return false;
      }
    }
    const nbt::Tag *data = field(*container, "data");
    if (paletteList.size() == 1) {
      if (data && (!data->isLongArray() || !data->asLongs().empty())) {
        error = "single palette has unexpected data";
        return false;
      }
      continue;
    }
    if (!data || !data->isLongArray()) {
      error = "multi palette has no data";
      return false;
    }
    const auto &dataLongs = data->asLongs();
    const unsigned bits = bitsForPalette(paletteList.size());
    if (bits > 32 ||
        dataLongs.size() != longCountForBits(bits)) {
      error = "palette data length is invalid";
      return false;
    }
    const std::size_t perLong = 64 / bits;
    const std::uint64_t mask = (std::uint64_t{1} << bits) - 1;
    for (std::size_t i = 0; i < kCells; ++i) {
      const std::uint64_t word =
          static_cast<std::uint64_t>(dataLongs[i / perLong]);
      const auto value = static_cast<std::size_t>(
          (word >> ((i % perLong) * bits)) & mask);
      if (value >= paletteList.size()) {
        error = "palette index is out of range";
        return false;
      }
    }
  }
  return true;
}

} // namespace

std::size_t PackedBlockStates::cell(std::size_t index) const {
  if (bitsPerEntry == 0)
    return 0;
  const std::size_t perLong = 64u / static_cast<std::size_t>(bitsPerEntry);
  if (index >= CellCount || index / perLong >= data.size())
    return std::numeric_limits<std::size_t>::max();
  return static_cast<std::size_t>(bit_packer::unpackAt(data, index, bitsPerEntry));
}

std::size_t PackedBiomes::cell(std::size_t index) const {
  if (bitsPerEntry == 0)
    return 0;
  const std::size_t perLong = 64u / static_cast<std::size_t>(bitsPerEntry);
  if (index >= CellCount || index / perLong >= data.size())
    return std::numeric_limits<std::size_t>::max();
  return static_cast<std::size_t>(bit_packer::unpackAt(data, index, bitsPerEntry));
}

DecodedChunk decodeChunkNbt(std::span<const std::uint8_t> bytes,
                            DecodeOptions options) {
  DecodedChunk result;
  try {
    result.root = nbt::parseRoot(bytes);
  } catch (const std::exception &error) {
    result.status = DecodeStatus::Corrupt;
    result.detail = error.what();
    return result;
  }
  if (const auto loadedDv =
          DataFixer::extractDataVersion(result.root.value, FixDomain::Chunk);
      loadedDv && *loadedDv < kDataVersion) {
    (void)DataFixer::upgradeChunkNbt(result.root);
  }
  const nbt::Tag &root = result.root.value;
  const auto version = integer(root, "DataVersion");
  if (!version || *version != kDataVersion) {
    result.status = DecodeStatus::Unsupported;
    result.detail = "chunk DataVersion is not 4786";
    return result;
  }
  const auto x = integer(root, "xPos");
  const auto z = integer(root, "zPos");
  if (!x || !z) {
    result.status = DecodeStatus::Corrupt;
    result.detail = "chunk xPos/zPos missing";
    return result;
  }
  result.chunkX = *x;
  result.chunkZ = *z;
  if (result.chunkX < kMinChunkCoordinate ||
      result.chunkX > kMaxChunkCoordinate ||
      result.chunkZ < kMinChunkCoordinate ||
      result.chunkZ > kMaxChunkCoordinate) {
    result.status = DecodeStatus::Unsupported;
    result.detail = "chunk xPos/zPos outside supported world bounds";
    return result;
  }
  result.statusName = stringValue(root, "Status");
  if (options.requireFullStatus) {
    if (result.statusName != "minecraft:full" && result.statusName != "full") {
      result.status = DecodeStatus::Unsupported;
      result.detail = "chunk is not full";
      return result;
    }
  } else if (!isValidChunkStatusName(result.statusName)) {
    result.status = DecodeStatus::Unsupported;
    result.detail = "chunk Status is unknown: " + result.statusName;
    return result;
  }
  if (const nbt::Tag *inhabited = field(root, "InhabitedTime")) {
    if (!inhabited->isLong()) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "InhabitedTime is not a long";
      return result;
    }
    result.inhabitedTime = inhabited->asNumber();
  }
  if (const nbt::Tag *lightOn = field(root, "isLightOn")) {
    if (!lightOn->isByte()) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "isLightOn is not a byte";
      return result;
    }
    result.isLightOn = lightOn->asNumber() != 0;
  }
  std::string error;
  const nbt::Tag *sections = field(root, "sections");
  if (!sections || !sections->isList() ||
      ((options.requireFullStatus || !sections->asList().empty()) &&
       sections->listElementType() != 10)) {
    result.status = DecodeStatus::Corrupt;
    result.detail = "sections is not a compound list";
    return result;
  }
  phmap::flat_hash_set<int> sectionYs;
  for (const nbt::Tag &sectionTag : sections->asList()) {
    std::int8_t y = 0;
    if (!parseSectionY(sectionTag, y)) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "section Y is missing";
      return result;
    }
    if (!sectionYs.insert(y).second) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "duplicate section Y";
      return result;
    }
    Section section;
    section.y = y;
    bool unsupportedBlock = false;
    section.blockStates = parseBlockStates(
        sectionTag, error, unsupportedBlock, options.allowUnimplementedBlocks);
    if (!error.empty()) {
      result.status = unsupportedBlock ? DecodeStatus::Unsupported
                                       : DecodeStatus::Corrupt;
      result.detail = error;
      return result;
    }
    section.biomes = parseBiomes(sectionTag, error);
    if (!error.empty()) {
      result.status = DecodeStatus::Corrupt;
      result.detail = error;
      return result;
    }
    if (!parseLightLayer(sectionTag, "BlockLight", section.blockLight, error) ||
        !parseLightLayer(sectionTag, "SkyLight", section.skyLight, error)) {
      result.status = DecodeStatus::Corrupt;
      result.detail = error;
      return result;
    }
    result.sections.push_back(std::move(section));
  }
  if (const nbt::Tag *carving = field(root, "carving_mask")) {
    if (!carving->isLongArray()) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "carving_mask is not a long array";
      return result;
    }
    const auto &carvingLongs = carving->asLongs();
    result.carvingMask.reserve(carvingLongs.size());
    for (std::int64_t v : carvingLongs)
      result.carvingMask.push_back(static_cast<std::uint64_t>(v));
  }
  if (const nbt::Tag *postProc = field(root, "PostProcessing")) {
    if (!postProc->isList()) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "PostProcessing is not a list";
      return result;
    }
    const auto &postList = postProc->asList();
    result.postProcessing.resize(postList.size());
    for (std::size_t i = 0; i < postList.size(); ++i) {
      const nbt::Tag &secTag = postList[i];
      if (!secTag.isList()) {
        result.status = DecodeStatus::Corrupt;
        result.detail = "PostProcessing section entry is not a list";
        return result;
      }
      const auto &secList = secTag.asList();
      auto &dst = result.postProcessing[i];
      dst.reserve(secList.size());
      for (const nbt::Tag &offsetTag : secList) {
        if (!offsetTag.isShort()) {
          result.status = DecodeStatus::Corrupt;
          result.detail = "PostProcessing offset entry is not a short";
          return result;
        }
        dst.push_back(static_cast<std::int16_t>(offsetTag.asNumber()));
      }
    }
  }
  // Java 26.1 SerializableChunkData.java:123-128:
  // `chunkData.getCompound("Heightmaps")` and `heightmapsTag.getLongArray(key)`
  // treat wrong-typed Heightmaps tags or individual entries as absent so intact
  // chunks still load and rebuild only missing/invalid heightmaps.
  if (const nbt::Tag *heightmaps = field(root, "Heightmaps");
      heightmaps && heightmaps->isCompound()) {
    static constexpr std::array<HeightmapType, 6> kAllHeightmapTypes{
        HeightmapType::WorldSurfaceWG, HeightmapType::WorldSurface,
        HeightmapType::OceanFloorWG,   HeightmapType::OceanFloor,
        HeightmapType::MotionBlocking, HeightmapType::MotionBlockingNoLeaves,
    };
    for (HeightmapType hmType : kAllHeightmapTypes) {
      const nbt::Tag *hmTag =
          field(*heightmaps, heightmapSerializationKey(hmType));
      if (!hmTag || !hmTag->isLongArray())
        continue;
      const auto &hmLongs = hmTag->asLongs();
      std::vector<std::uint64_t> words;
      words.reserve(hmLongs.size());
      for (std::int64_t v : hmLongs)
        words.push_back(static_cast<std::uint64_t>(v));
      result.heightmaps.emplace(hmType, std::move(words));
    }
  }
  result.blockTicks = parseTickList(result.root, "block_ticks", error);
  if (!error.empty()) {
    result.status = DecodeStatus::Corrupt;
    result.detail = error;
    return result;
  }
  result.fluidTicks = parseTickList(result.root, "fluid_ticks", error);
  if (!error.empty()) {
    result.status = DecodeStatus::Corrupt;
    result.detail = error;
    return result;
  }
  if (const nbt::Tag *blockEntities = field(root, "block_entities")) {
    if (!blockEntities->isList() ||
        (!blockEntities->asList().empty() &&
         blockEntities->listElementType() != 10)) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "block_entities is invalid";
      return result;
    }
    const auto &beList = blockEntities->asList();
    phmap::flat_hash_set<std::tuple<int, int, int>, BlockTupleHash>
        pistonPositions;
    for (const nbt::Tag &entry : beList) {
      if (!entry.isCompound()) {
        result.status = DecodeStatus::Corrupt;
        result.detail = "block entity entry is not a compound";
        return result;
      }
      const nbt::Tag *idTag = field(entry, "id");
      const nbt::Tag *xTag = field(entry, "x");
      const nbt::Tag *yTag = field(entry, "y");
      const nbt::Tag *zTag = field(entry, "z");
      if (!idTag || !idTag->isString() || idTag->asStringView().empty() ||
          !xTag || !xTag->isInt() || !yTag || !yTag->isInt() || !zTag ||
          !zTag->isInt()) {
        result.status = DecodeStatus::Corrupt;
        result.detail = "block entity entry is missing valid id/x/y/z";
        return result;
      }
      const std::string_view idView = idTag->asStringView();
      if (idView == "minecraft:piston" || idView == "piston") {
        MovingPistonEntity piston;
        bool supported = false;
        std::string blockEntityError;
        if (!parseMovingPistonEntity(entry, result.chunkX, result.chunkZ,
                                     piston, supported, blockEntityError)) {
          result.hasUnsupportedBlockEntities = true;
          result.blockEntityError = blockEntityError.empty()
                                        ? "invalid block entity"
                                        : std::move(blockEntityError);
          break;
        }
        if (!pistonPositions.emplace(piston.x, piston.y, piston.z).second) {
          result.hasUnsupportedBlockEntities = true;
          result.blockEntityError =
              "duplicate moving piston block entity position";
          break;
        }
        result.movingPistons.push_back(piston);
      }
    }
    if (!result.hasUnsupportedBlockEntities) {
      const auto cells =
          movingPistonTerrainCells(result.sections, result.chunkX, result.chunkZ);
      if (cells != pistonPositions) {
        result.hasUnsupportedBlockEntities = true;
        result.blockEntityError =
            "moving_piston terrain cells and block entities do not match";
      }
    }
    result.blockEntities.assign(beList.begin(), beList.end());
  } else {
    const auto cells =
        movingPistonTerrainCells(result.sections, result.chunkX, result.chunkZ);
    if (!cells.empty()) {
      result.hasUnsupportedBlockEntities = true;
      result.blockEntityError =
          "moving_piston terrain cells have no block entity";
    }
  }
  if (const nbt::Tag *entities = field(root, "entities")) {
    if (!entities->isList() ||
        (!entities->asList().empty() && entities->listElementType() != 10)) {
      result.status = DecodeStatus::Corrupt;
      result.detail = "entities is invalid";
      return result;
    }
    const auto &entList = entities->asList();
    result.entities.assign(entList.begin(), entList.end());
  }
  if (const nbt::Tag *structures = field(root, "structures");
      structures && structures->isCompound()) {
    result.structuresTag = *structures;
  }
  if (const nbt::Tag *blendingData = field(root, "blending_data");
      blendingData && blendingData->isCompound()) {
    result.blendingDataTag = *blendingData;
  }
  result.status = DecodeStatus::Ok;
  return result;
}

DecodedChunk decodeChunkAt(const std::filesystem::path &regionDirectory,
                           int chunkX, int chunkZ, DecodeOptions options) {
  const region::ReadResult read =
      region::readChunkNbt(regionDirectory, chunkX, chunkZ);
  if (!read) {
    DecodedChunk result;
    result.status = read.status == region::ReadStatus::Missing
                        ? DecodeStatus::Missing
                        : read.status == region::ReadStatus::Unsupported
                              ? DecodeStatus::Unsupported
                              : DecodeStatus::Corrupt;
    result.detail = read.detail;
    return result;
  }
  DecodedChunk result = decodeChunkNbt(read.nbt, options);
  if (result.status == DecodeStatus::Ok &&
      (result.chunkX != chunkX || result.chunkZ != chunkZ)) {
    result.status = DecodeStatus::Corrupt;
    result.detail = "chunk NBT coordinates do not match requested slot";
  }
  return result;
}

bool validateChunkRootForSave(const nbt::RootTag &root, std::string &error,
                              bool allowRegisteredUnsupported) {
  error.clear();
  return validateEditableRoot(root, error) &&
         validateSectionsReadOnly(root.value, error,
                                  allowRegisteredUnsupported);
}

namespace {
nbt::Tag savedTickTag(const SavedTick &tick) {
  nbt::Tag entry = nbt::Tag::makeCompound();
  entry.put("i", nbt::Tag::makeString(tick.id));
  entry.put("x", nbt::Tag::makeInt(tick.x));
  entry.put("y", nbt::Tag::makeInt(tick.y));
  entry.put("z", nbt::Tag::makeInt(tick.z));
  entry.put("t", nbt::Tag::makeInt(tick.delay));
  entry.put("p", nbt::Tag::makeInt(std::clamp(tick.priority, -3, 3)));
  return entry;
}

void replaceRootList(nbt::RootTag &root, std::string_view key,
                     const std::vector<SavedTick> &ticks) {
  std::vector<nbt::Tag> list;
  list.reserve(ticks.size());
  for (const SavedTick &tick : ticks)
    list.push_back(savedTickTag(tick));
  root.value.put(std::string(key), nbt::Tag::makeList(10, std::move(list)));
}
} // namespace

bool patchChunkTicks(nbt::RootTag &root, const TickListPatch &patch,
                     std::string &error) {
  error.clear();
  if (!root.value.isCompound()) {
    error = "chunk root is not a compound";
    return false;
  }
  for (const auto *ticks : {patch.blockTicks ? &*patch.blockTicks
                                            : nullptr,
                            patch.fluidTicks ? &*patch.fluidTicks : nullptr}) {
    if (!ticks)
      continue;
    for (const SavedTick &tick : *ticks) {
      if (tick.id.empty()) {
        error = "saved tick has an empty id";
        return false;
      }
    }
  }
  if (patch.blockTicks)
    replaceRootList(root, "block_ticks", *patch.blockTicks);
  if (patch.fluidTicks)
    replaceRootList(root, "fluid_ticks", *patch.fluidTicks);
  return true;
}

bool patchChunkPostProcessing(
    nbt::RootTag &root,
    std::span<const std::vector<std::int16_t>> postProcessing,
    std::string &error) {
  error.clear();
  if (!root.value.isCompound()) {
    error = "chunk root is not a compound";
    return false;
  }
  nbt::Tag postProcTag =
      nbt::Tag::makeList(postProcessing.empty() ? 0 : 9);
  auto &outer = postProcTag.asList();
  outer.reserve(postProcessing.size());
  for (const auto &sectionOffsets : postProcessing) {
    if (sectionOffsets.empty()) {
      outer.push_back(nbt::Tag::makeList(0));
      continue;
    }
    std::vector<nbt::Tag> shorts;
    shorts.reserve(sectionOffsets.size());
    for (std::int16_t packed : sectionOffsets)
      shorts.push_back(nbt::Tag::makeShort(packed));
    outer.push_back(nbt::Tag::makeList(2, std::move(shorts)));
  }
  setCompoundField(root.value, "PostProcessing", std::move(postProcTag));
  return true;
}

bool patchBlockEntities(nbt::RootTag &root,
                        std::span<const nbt::Tag> blockEntities,
                        std::string &error) {
  error.clear();
  if (!validateEditableRoot(root, error))
    return false;
  const int chunkX = integer(root.value, "xPos").value();
  const int chunkZ = integer(root.value, "zPos").value();

  phmap::flat_hash_set<std::tuple<int, int, int>, BlockTupleHash> seenPositions;
  for (const nbt::Tag &entry : blockEntities) {
    if (!entry.isCompound()) {
      error = "block entity entry is not a compound";
      return false;
    }
    const nbt::Tag *idTag = field(entry, "id");
    const nbt::Tag *xTag = field(entry, "x");
    const nbt::Tag *yTag = field(entry, "y");
    const nbt::Tag *zTag = field(entry, "z");
    if (!idTag || !idTag->isString() || idTag->asStringView().empty() ||
        !xTag || !xTag->isInt() || !yTag || !yTag->isInt() || !zTag ||
        !zTag->isInt()) {
      error = "block entity entry is missing valid id/x/y/z";
      return false;
    }
    const int bx = static_cast<int>(xTag->asNumber());
    const int by = static_cast<int>(yTag->asNumber());
    const int bz = static_cast<int>(zTag->asNumber());
    if ((bx >> 4) != chunkX || (bz >> 4) != chunkZ) {
      error = "block entity is outside its chunk";
      return false;
    }
    if (!seenPositions.emplace(bx, by, bz).second) {
      error = "duplicate block entity position";
      return false;
    }
  }

  setCompoundField(
      root.value, "block_entities",
      nbt::Tag::makeList(10, std::vector<nbt::Tag>(blockEntities.begin(),
                                                 blockEntities.end())));
  return true;
}

bool patchMovingPistonEntities(
    nbt::RootTag &root, std::span<const MovingPistonEntity> entities,
    std::string &error) {
  error.clear();
  if (!validateEditableRoot(root, error))
    return false;
  const int chunkX = integer(root.value, "xPos").value();
  const int chunkZ = integer(root.value, "zPos").value();
  phmap::flat_hash_set<std::tuple<int, int, int>, BlockTupleHash> expected;
  for (const MovingPistonEntity &entity : entities) {
    if ((entity.x >> 4) != chunkX || (entity.z >> 4) != chunkZ) {
      error = "moving piston entity is outside its chunk";
      return false;
    }
    if (entity.facing > 5 || !std::isfinite(entity.progressO)) {
      error = "moving piston entity has invalid facing/progress";
      return false;
    }
    if (!isSupportedBlock(entity.movedState.name()) ||
        !entity.movedState.isSchemaState()) {
      error = "moving piston movedState is unsupported";
      return false;
    }
    if (!expected.emplace(entity.x, entity.y, entity.z).second) {
      error = "duplicate moving piston entity position";
      return false;
    }
  }

  phmap::flat_hash_set<std::tuple<int, int, int>, BlockTupleHash>
      terrainPositions;
  const nbt::Tag *sections = field(root.value, "sections");
  for (const nbt::Tag &section : sections->asList()) {
    const nbt::Tag *states = field(section, "block_states");
    if (!states)
      continue;
    const nbt::Tag *palette = field(*states, "palette");
    const nbt::Tag *data = field(*states, "data");
    if (!palette || !palette->isList() || palette->asList().empty())
      continue;
    const auto &paletteList = palette->asList();
    bool movingInPalette = false;
    for (const nbt::Tag &entry : paletteList)
      movingInPalette =
          movingInPalette || stringView(entry, "Name") == "minecraft:moving_piston";
    if (!movingInPalette)
      continue;
    std::int8_t sectionY = 0;
    if (!parseSectionY(section, sectionY)) {
      error = "moving_piston section Y is invalid";
      return false;
    }
    const unsigned bits =
        paletteList.size() <= 1
            ? 0
            : std::max(4u, static_cast<unsigned>(
                               std::bit_width(paletteList.size() - 1)));
    const std::size_t perLong = bits == 0 ? 1 : 64 / bits;
    if (bits != 0 && (!data || !data->isLongArray() ||
                      data->asLongs().size() != (kCells + perLong - 1) / perLong)) {
      error = "moving_piston section data is invalid";
      return false;
    }
    const auto *dataLongs = bits == 0 ? nullptr : &data->asLongs();
    for (std::size_t cell = 0; cell < kCells; ++cell) {
      const std::size_t value =
          bits == 0 ? 0
                    : static_cast<std::size_t>(
                          (static_cast<std::uint64_t>((*dataLongs)[cell / perLong]) >>
                           ((cell % perLong) * bits)) &
                          ((std::uint64_t{1} << bits) - 1));
      if (value >= paletteList.size()) {
        error = "moving_piston palette index is out of range";
        return false;
      }
      if (stringView(paletteList[value], "Name") !=
          "minecraft:moving_piston")
        continue;
      const std::int64_t blockX =
          static_cast<std::int64_t>(chunkX) * 16 +
          static_cast<int>(cell & 15);
      const std::int64_t blockZ =
          static_cast<std::int64_t>(chunkZ) * 16 +
          static_cast<int>((cell >> 4) & 15);
      if (blockX < std::numeric_limits<int>::min() ||
          blockX > std::numeric_limits<int>::max() ||
          blockZ < std::numeric_limits<int>::min() ||
          blockZ > std::numeric_limits<int>::max()) {
        error = "moving_piston coordinate overflows int";
        return false;
      }
      terrainPositions.emplace(
          static_cast<int>(blockX),
          sectionY * 16 + static_cast<int>((cell >> 8) & 15),
          static_cast<int>(blockZ));
    }
  }
  if (terrainPositions != expected) {
    error = "moving_piston terrain cells and block entities do not match";
    return false;
  }

  std::vector<nbt::Tag> encoded;
  encoded.reserve(entities.size());
  for (const MovingPistonEntity &entity : entities) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    entry.put("id", nbt::Tag::makeString("minecraft:piston"));
    entry.put("x", nbt::Tag::makeInt(entity.x));
    entry.put("y", nbt::Tag::makeInt(entity.y));
    entry.put("z", nbt::Tag::makeInt(entity.z));
    entry.put("keepPacked", nbt::Tag::makeByte(0));
    entry.put("components", nbt::Tag::makeCompound());
    entry.put("blockState", makePaletteEntry(entity.movedState));
    entry.put("facing", nbt::Tag::makeByte(static_cast<std::int8_t>(entity.facing)));
    entry.put("progress", nbt::Tag::makeFloat(entity.progressO));
    entry.put("extending", nbt::Tag::makeByte(entity.extending ? 1 : 0));
    entry.put("source", nbt::Tag::makeByte(entity.source ? 1 : 0));
    encoded.push_back(std::move(entry));
  }
  return patchBlockEntities(root, encoded, error);
}

bool patchChunkLight(nbt::RootTag &root, const ChunkLightPatch &patch,
                     std::string &error) {
  error.clear();
  if (!validateEditableRoot(root, error))
    return false;
  phmap::flat_hash_set<std::int8_t> seenPatchYs;
  for (const SectionLightPatch &entry : patch.sections) {
    if (!seenPatchYs.insert(entry.y).second) {
      error = "duplicate light section Y";
      return false;
    }
  }
  nbt::Tag *sections = mutableField(root.value, "sections");
  const auto &validatedSectionsList = sections->asList();
  phmap::flat_hash_map<std::int8_t, std::size_t> existingIndex;
  for (std::size_t i = 0; i < validatedSectionsList.size(); ++i) {
    std::int8_t y = 0;
    if (!parseSectionY(validatedSectionsList[i], y)) {
      error = "section Y is missing";
      return false;
    }
    if (!existingIndex.emplace(y, i).second) {
      error = "duplicate section Y";
      return false;
    }
  }

  setCompoundField(root.value, "isLightOn",
                   nbt::Tag::makeByte(patch.isLightOn ? 1 : 0));
  // `setCompoundField` on `root.value` may reallocate `Compound::entries_` and
  // invalidate `sections` / `validatedSectionsList`; re-fetch before mutating.
  sections = mutableField(root.value, "sections");
  auto &sectionsList = sections->asList();

  if (!patch.isLightOn) {
    for (nbt::Tag &sec : sectionsList) {
      eraseCompoundField(sec, "BlockLight");
      eraseCompoundField(sec, "SkyLight");
    }
  } else {
    phmap::flat_hash_map<std::int8_t, const SectionLightPatch *> patchByY;
    for (const SectionLightPatch &entry : patch.sections)
      patchByY.emplace(entry.y, &entry);

    for (nbt::Tag &sec : sectionsList) {
      std::int8_t y = 0;
      parseSectionY(sec, y);
      auto it = patchByY.find(y);
      if (it == patchByY.end()) {
        eraseCompoundField(sec, "BlockLight");
        eraseCompoundField(sec, "SkyLight");
        continue;
      }
      const SectionLightPatch &entry = *it->second;
      if (entry.blockLight && !isAllZeroLight(*entry.blockLight)) {
        setCompoundField(sec, "BlockLight",
                         makeLightByteArrayTag(*entry.blockLight));
      } else {
        eraseCompoundField(sec, "BlockLight");
      }
      // SkyLight 中“显式全零层”与“缺失层（向下继承上方亮度）”语义不同，
      // 只要补丁给出了 SkyLight 数组就必须保留，仅在 nullopt（Missing）时移除。
      if (entry.skyLight) {
        setCompoundField(sec, "SkyLight",
                         makeLightByteArrayTag(*entry.skyLight));
      } else {
        eraseCompoundField(sec, "SkyLight");
      }
    }

    for (const SectionLightPatch &entry : patch.sections) {
      if (existingIndex.contains(entry.y))
        continue;
      const bool hasBlock =
          entry.blockLight && !isAllZeroLight(*entry.blockLight);
      const bool hasSky = entry.skyLight.has_value();
      if (!hasBlock && !hasSky)
        continue;
      nbt::Tag sec = nbt::Tag::makeCompound();
      setCompoundField(sec, "Y", nbt::Tag::makeByte(entry.y));
      if (hasBlock) {
        setCompoundField(sec, "BlockLight",
                         makeLightByteArrayTag(*entry.blockLight));
      }
      if (hasSky) {
        setCompoundField(sec, "SkyLight",
                         makeLightByteArrayTag(*entry.skyLight));
      }
      auto insertPos = sectionsList.begin();
      while (insertPos != sectionsList.end()) {
        std::int8_t curY = 0;
        if (parseSectionY(*insertPos, curY) && curY > entry.y)
          break;
        ++insertPos;
      }
      sectionsList.insert(insertPos, std::move(sec));
    }
  }

  // Prune empty light-only sections (only have "Y") so repeated saves stay tidy.
  std::erase_if(sectionsList, [](const nbt::Tag &sec) {
    return sec.isCompound() && sec.asCompound().size() == 1 &&
           sec.contains("Y");
  });
  return true;
}

PatchResult patchBlockStatesImpl(nbt::RootTag &root,
                                 const EditView &edits) {
  PatchResult result;
  if (edits.empty())
    return result;
  if (!validateEditableRoot(root, result.error))
    return result;

  const Block *airBlock = findBlockByName("minecraft:air");
  const BlockState airState = airBlock ? airBlock->defaultState() : BlockState{};
  const std::optional<int> yPos = integer(root.value, "yPos");

  std::vector<SectionPatchGroup> groups;
  for (std::size_t i = 0; i < edits.size(); ++i) {
    const std::uint16_t localIndex = edits.localIndex(i);
    if (localIndex >= kCells) {
      result.error = "local block index is out of range";
      return result;
    }
    const BlockState state = edits.state(i);
    if (edits.compact() && state.id() != edits.stateId(i)) {
      result.error = "unknown block state id";
      return result;
    }
    if (!state.isSchemaState() || findBlockByName(state.name()) == nullptr) {
      result.error = "unknown or unsupported block state";
      return result;
    }
    const std::int8_t secY = edits.sectionY(i);
    if (secY < -127 || secY > 126 || (yPos && secY < *yPos)) {
      result.error = "section Y is out of range";
      return result;
    }
    auto group = std::find_if(
        groups.begin(), groups.end(),
        [secY](const SectionPatchGroup &candidate) {
          return candidate.sectionY == secY;
        });
    if (group == groups.end()) {
      nbt::Tag *section = sectionAt(root, secY);
      SectionPatchGroup prepared;
      prepared.sectionY = secY;
      prepared.section = section;
      if (!section) {
        prepared.needsSectionSynthesis = true;
        prepared.needsBlockStatesSynthesis = true;
      } else {
        if (!section->isCompound()) {
          result.error = "section Y is missing";
          return result;
        }
        nbt::Tag *container = mutableField(*section, "block_states");
        if (!container) {
          prepared.needsBlockStatesSynthesis = true;
        } else {
          if (!container->isCompound()) {
            result.error = "section has no block_states";
            return result;
          }
          nbt::Tag *palette = mutableField(*container, "palette");
          if (!palette || !palette->isList() ||
              palette->listElementType() != 10 || palette->asList().empty()) {
            result.error = "section block_states palette is invalid";
            return result;
          }
          prepared.container = container;
          prepared.palette = palette;
          prepared.data = mutableField(*container, "data");
        }
      }
      groups.push_back(std::move(prepared));
      group = std::prev(groups.end());
    }
    group->editIndices.push_back(i);
  }

  // Validate every target section before touching the owned root. Preparation
  // decodes indices into a bounded scratch array but does not retain or clone
  // any section payload.
  for (SectionPatchGroup &group : groups) {
    if (!group.needsBlockStatesSynthesis) {
      if (!prepareSectionPatch(group, edits, result.error))
        return result;
      group.needsWrite = true;
    } else {
      bool hasNonAirEdit = false;
      for (std::size_t editIndex : selectedSectionEdits(group, edits)) {
        if (edits.stateId(editIndex) != airState.id()) {
          hasNonAirEdit = true;
          break;
        }
      }
      group.needsWrite = hasNonAirEdit;
    }
  }

  if (nbt::Tag *sections = mutableField(root.value, "sections")) {
    auto &sectionsList = sections->asList();
    for (const SectionPatchGroup &group : groups) {
      if (!group.needsSectionSynthesis || !group.needsWrite)
        continue;
      nbt::Tag sec = nbt::Tag::makeCompound();
      sec.put("Y", nbt::Tag::makeByte(group.sectionY));
      auto insertPos = sectionsList.begin();
      while (insertPos != sectionsList.end()) {
        std::int8_t curY = 0;
        if (parseSectionY(*insertPos, curY) && curY > group.sectionY)
          break;
        ++insertPos;
      }
      sectionsList.insert(insertPos, std::move(sec));
    }
  }

  for (SectionPatchGroup &group : groups) {
    if (!group.needsWrite)
      continue;
    group.section = sectionAt(root, group.sectionY);
    if (!group.section || !group.section->isCompound()) {
      result.error = "section Y is missing";
      return result;
    }
    if (group.needsBlockStatesSynthesis) {
      nbt::Tag states = nbt::Tag::makeCompound();
      nbt::Tag palette = nbt::Tag::makeList(10);
      palette.asList().push_back(makePaletteEntry(airState));
      states.put("palette", std::move(palette));
      group.section->put("block_states", std::move(states));
      group.container = mutableField(*group.section, "block_states");
      group.palette = mutableField(*group.container, "palette");
      group.data = nullptr;
      group.paletteIndex.clear();
      group.paletteIndex.emplace(airState.id(), 0);
      group.oldPaletteStateIds = {airState.id()};
    } else {
      group.container = mutableField(*group.section, "block_states");
      group.palette = mutableField(*group.container, "palette");
      group.data = mutableField(*group.container, "data");
    }
    const std::size_t before = result.changedCells;
    if (!applySectionPatch(group, edits, result.changedCells, result.error))
      return result;
    if (result.changedCells != before)
      ++result.repackedSections;
  }
  if (result.changedCells == 0)
    return result;

  result.edited = true;
  if (nbt::Tag *light = mutableField(root.value, "isLightOn"))
    *light = nbt::Tag::makeByte(0);
  if (nbt::Tag *heightmaps = mutableField(root.value, "Heightmaps");
      heightmaps && heightmaps->isCompound())
    heightmaps->asCompound().clear();
  return result;
}

PatchResult patchBlockStates(nbt::RootTag &root,
                             std::span<const BlockEdit> edits) {
  return patchBlockStatesImpl(root, EditView(edits));
}

PatchResult patchBlockStatesCompact(
    nbt::RootTag &root, std::span<const CompactBlockEdit> edits) {
  return patchBlockStatesImpl(root, EditView(edits));
}

EditResult setBlockState(const DecodedChunk &chunk, std::int8_t sectionY,
                         std::uint16_t localIndex, const BlockState &state) {
  EditResult result;
  if (chunk.status != DecodeStatus::Ok) {
    result.error = "chunk is not a validated FULL chunk";
    return result;
  }
  result.root = chunk.root;
  const BlockEdit edit{sectionY, localIndex, state};
  PatchResult patch = patchBlockStates(result.root,
                                       std::span<const BlockEdit>(&edit, 1));
  result.edited = patch.edited;
  result.error = std::move(patch.error);
  return result;
}

EditResult setBlockState(DecodedChunk &&chunk, std::int8_t sectionY,
                         std::uint16_t localIndex, const BlockState &state) {
  EditResult result;
  if (chunk.status != DecodeStatus::Ok) {
    result.error = "chunk is not a validated FULL chunk";
    return result;
  }
  result.root = std::move(chunk.root);
  const BlockEdit edit{sectionY, localIndex, state};
  PatchResult patch = patchBlockStates(result.root,
                                       std::span<const BlockEdit>(&edit, 1));
  result.edited = patch.edited;
  result.error = std::move(patch.error);
  return result;
}

std::vector<std::uint8_t> encodeChunkNbt(const nbt::RootTag &root) {
  return nbt::writeRoot(root);
}
std::vector<std::uint8_t> encodeChunkNbt(const DecodedChunk &chunk) {
  return encodeChunkNbt(chunk.root);
}

} // namespace tuff::terrain
