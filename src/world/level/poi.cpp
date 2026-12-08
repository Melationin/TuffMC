#include "tuff/world/level/poi.hpp"

#include "tuff/world/level/world.hpp"
#include "tuff/core/nbt.hpp"
#include "tuff/world/chunk/region.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

namespace tuff {
namespace detail {
const std::uint8_t *gPoiStateData = nullptr;
std::uint32_t gPoiStateCount = 0;
} // namespace detail

namespace {

// Exact vanilla order from net.minecraft.world.entity.ai.village.poi.PoiTypes.
constexpr std::array<PoiTypeSpec, kPoiTypeCount + 1> kPoiTypeSpecs{{
    {PoiTypeId::None, "", 0, 0},
    {PoiTypeId::Armorer, "minecraft:armorer", 1, 1},
    {PoiTypeId::Butcher, "minecraft:butcher", 1, 1},
    {PoiTypeId::Cartographer, "minecraft:cartographer", 1, 1},
    {PoiTypeId::Cleric, "minecraft:cleric", 1, 1},
    {PoiTypeId::Farmer, "minecraft:farmer", 1, 1},
    {PoiTypeId::Fisherman, "minecraft:fisherman", 1, 1},
    {PoiTypeId::Fletcher, "minecraft:fletcher", 1, 1},
    {PoiTypeId::Leatherworker, "minecraft:leatherworker", 1, 1},
    {PoiTypeId::Librarian, "minecraft:librarian", 1, 1},
    {PoiTypeId::Mason, "minecraft:mason", 1, 1},
    {PoiTypeId::Shepherd, "minecraft:shepherd", 1, 1},
    {PoiTypeId::Toolsmith, "minecraft:toolsmith", 1, 1},
    {PoiTypeId::Weaponsmith, "minecraft:weaponsmith", 1, 1},
    {PoiTypeId::Home, "minecraft:home", 1, 1},
    {PoiTypeId::Meeting, "minecraft:meeting", 32, 6},
    {PoiTypeId::Beehive, "minecraft:beehive", 0, 1},
    {PoiTypeId::BeeNest, "minecraft:bee_nest", 0, 1},
    {PoiTypeId::NetherPortal, "minecraft:nether_portal", 0, 1},
    {PoiTypeId::Lodestone, "minecraft:lodestone", 0, 1},
    {PoiTypeId::LightningRod, "minecraft:lightning_rod", 0, 1},
    {PoiTypeId::TestInstance, "minecraft:test_instance", 0, 1},
}};

std::vector<std::uint8_t> gOwnedPoiStateTable;
std::once_flag gPoiStateInitOnce;

void registerAllStatesOfBlock(std::vector<std::uint8_t> &table,
                              const Block &block, PoiTypeId type) {
  const BlockState::Id first = block.firstState();
  const BlockState::Id end = first + block.stateCount();
  if (end > table.size())
    table.resize(end, 0);
  const auto val = static_cast<std::uint8_t>(type);
  for (BlockState::Id id = first; id < end; ++id)
    table[id] = val;
}

void registerBedHeadStates(std::vector<std::uint8_t> &table,
                           const Block &block) {
  const BlockState::Id first = block.firstState();
  const BlockState::Id end = first + block.stateCount();
  if (end > table.size())
    table.resize(end, 0);
  const auto val = static_cast<std::uint8_t>(PoiTypeId::Home);
  for (BlockState::Id id = first; id < end; ++id) {
    if (BlockState::fromId(id).getView("part") == "head")
      table[id] = val;
  }
}

void buildPoiStateTableImpl() {
  std::vector<std::uint8_t> table;
  table.reserve(30000);

  registerAllStatesOfBlock(table, Blocks::BLAST_FURNACE, PoiTypeId::Armorer);
  registerAllStatesOfBlock(table, Blocks::SMOKER, PoiTypeId::Butcher);
  registerAllStatesOfBlock(table, Blocks::CARTOGRAPHY_TABLE,
                           PoiTypeId::Cartographer);
  registerAllStatesOfBlock(table, Blocks::BREWING_STAND, PoiTypeId::Cleric);
  registerAllStatesOfBlock(table, Blocks::COMPOSTER, PoiTypeId::Farmer);
  registerAllStatesOfBlock(table, Blocks::BARREL, PoiTypeId::Fisherman);
  registerAllStatesOfBlock(table, Blocks::FLETCHING_TABLE, PoiTypeId::Fletcher);
  registerAllStatesOfBlock(table, Blocks::CAULDRON, PoiTypeId::Leatherworker);
  registerAllStatesOfBlock(table, Blocks::WATER_CAULDRON,
                           PoiTypeId::Leatherworker);
  registerAllStatesOfBlock(table, Blocks::LAVA_CAULDRON,
                           PoiTypeId::Leatherworker);
  registerAllStatesOfBlock(table, Blocks::POWDER_SNOW_CAULDRON,
                           PoiTypeId::Leatherworker);
  registerAllStatesOfBlock(table, Blocks::LECTERN, PoiTypeId::Librarian);
  registerAllStatesOfBlock(table, Blocks::STONECUTTER, PoiTypeId::Mason);
  registerAllStatesOfBlock(table, Blocks::LOOM, PoiTypeId::Shepherd);
  registerAllStatesOfBlock(table, Blocks::SMITHING_TABLE, PoiTypeId::Toolsmith);
  registerAllStatesOfBlock(table, Blocks::GRINDSTONE, PoiTypeId::Weaponsmith);

  const std::array<const Block *, 16> beds{{
      &Blocks::WHITE_BED,      &Blocks::ORANGE_BED,     &Blocks::MAGENTA_BED,
      &Blocks::LIGHT_BLUE_BED, &Blocks::YELLOW_BED,     &Blocks::LIME_BED,
      &Blocks::PINK_BED,       &Blocks::GRAY_BED,       &Blocks::LIGHT_GRAY_BED,
      &Blocks::CYAN_BED,       &Blocks::PURPLE_BED,     &Blocks::BLUE_BED,
      &Blocks::BROWN_BED,      &Blocks::GREEN_BED,      &Blocks::RED_BED,
      &Blocks::BLACK_BED,
  }};
  for (const Block *bed : beds)
    registerBedHeadStates(table, *bed);

  registerAllStatesOfBlock(table, Blocks::BELL, PoiTypeId::Meeting);
  registerAllStatesOfBlock(table, Blocks::BEEHIVE, PoiTypeId::Beehive);
  registerAllStatesOfBlock(table, Blocks::BEE_NEST, PoiTypeId::BeeNest);
  registerAllStatesOfBlock(table, Blocks::NETHER_PORTAL,
                           PoiTypeId::NetherPortal);
  registerAllStatesOfBlock(table, Blocks::LODESTONE, PoiTypeId::Lodestone);
  registerAllStatesOfBlock(table, Blocks::TEST_INSTANCE_BLOCK,
                           PoiTypeId::TestInstance);

  const std::array<const Block *, 8> lightningRods{{
      &Blocks::LIGHTNING_ROD,
      &Blocks::EXPOSED_LIGHTNING_ROD,
      &Blocks::WEATHERED_LIGHTNING_ROD,
      &Blocks::OXIDIZED_LIGHTNING_ROD,
      &Blocks::WAXED_LIGHTNING_ROD,
      &Blocks::WAXED_EXPOSED_LIGHTNING_ROD,
      &Blocks::WAXED_WEATHERED_LIGHTNING_ROD,
      &Blocks::WAXED_OXIDIZED_LIGHTNING_ROD,
  }};
  for (const Block *rod : lightningRods)
    registerAllStatesOfBlock(table, *rod, PoiTypeId::LightningRod);

  gOwnedPoiStateTable = std::move(table);
  detail::gPoiStateData = gOwnedPoiStateTable.data();
  detail::gPoiStateCount = static_cast<std::uint32_t>(gOwnedPoiStateTable.size());
}

constexpr std::int64_t distSq64(PoiPos a, PoiPos b) noexcept {
  const std::int64_t dx = static_cast<std::int64_t>(a.x) - b.x;
  const std::int64_t dy = static_cast<std::int64_t>(a.y) - b.y;
  const std::int64_t dz = static_cast<std::int64_t>(a.z) - b.z;
  return dx * dx + dy * dy + dz * dz;
}

constexpr std::int64_t minChunkHorizDistSq(PoiPos center, int chunkX,
                                           int chunkZ) noexcept {
  const int minX = chunkX * 16;
  const int minZ = chunkZ * 16;
  const int cx = std::clamp(center.x, minX, minX + 15);
  const int cz = std::clamp(center.z, minZ, minZ + 15);
  const std::int64_t dx = static_cast<std::int64_t>(center.x) - cx;
  const std::int64_t dz = static_cast<std::int64_t>(center.z) - cz;
  return dx * dx + dz * dz;
}

constexpr std::int64_t minSectionDistSq(PoiPos center, int chunkX,
                                        int secBaseY, int chunkZ) noexcept {
  const int minX = chunkX * 16;
  const int minZ = chunkZ * 16;
  const int cx = std::clamp(center.x, minX, minX + 15);
  const int cy = std::clamp(center.y, secBaseY, secBaseY + 15);
  const int cz = std::clamp(center.z, minZ, minZ + 15);
  const std::int64_t dx = static_cast<std::int64_t>(center.x) - cx;
  const std::int64_t dy = static_cast<std::int64_t>(center.y) - cy;
  const std::int64_t dz = static_cast<std::int64_t>(center.z) - cz;
  return dx * dx + dy * dy + dz * dz;
}

constexpr std::int64_t ringLowerBoundDistSq(PoiPos center, int originCx,
                                            int originCz, int ring,
                                            std::int64_t minWorldYDistSq) noexcept {
  if (ring <= 0)
    return minWorldYDistSq;
  const int ox = center.x - originCx * 16;
  const int oz = center.z - originCz * 16;
  const int edge = std::min({ox + 1, 16 - ox, oz + 1, 16 - oz});
  const std::int64_t d = static_cast<std::int64_t>(ring - 1) * 16 + edge;
  return d * d + minWorldYDistSq;
}

struct PortalCandidate {
  std::int64_t distSq = 0;
  int chunkZ = 0;
  int chunkX = 0;
  int sectionIndex = 0;
  std::uint16_t localPos = 0;
  PoiMatch match;
};

struct SphereCandidate {
  std::int64_t distSq = 0;
  int chunkZ = 0;
  int chunkX = 0;
  int sectionIndex = 0;
  std::uint16_t localPos = 0;
  PoiMatch match;
};

// Portal tie-breaking matches PortalForcer.java:49 (distSqr, then lowest Y),
// with deterministic chunk/section/cell order on exact ties.
bool portalLess(const PortalCandidate &a, const PortalCandidate &b) noexcept {
  return std::tie(a.distSq, a.match.pos.y, a.chunkZ, a.chunkX, a.sectionIndex,
                  a.localPos) < std::tie(b.distSq, b.match.pos.y, b.chunkZ,
                                         b.chunkX, b.sectionIndex, b.localPos);
}

bool sphereLess(const SphereCandidate &a, const SphereCandidate &b) noexcept {
  return std::tie(a.distSq, a.chunkZ, a.chunkX, a.sectionIndex, a.localPos) <
         std::tie(b.distSq, b.chunkZ, b.chunkX, b.sectionIndex, b.localPos);
}

// Visit all chunks on the Chebyshev ring max(|dx|, |dz|) == ring clamped to bounds.
template <class Fn>
void forEachChunkInRing(int originCx, int originCz, int ring, int minCx,
                        int maxCx, int minCz, int maxCz, Fn &&fn) {
  if (ring == 0) {
    if (originCx >= minCx && originCx <= maxCx && originCz >= minCz &&
        originCz <= maxCz)
      fn(originCx, originCz);
    return;
  }
  const int topZ = originCz - ring;
  const int bottomZ = originCz + ring;
  const int leftX = originCx - ring;
  const int rightX = originCx + ring;
  const int xLo = std::max(minCx, leftX);
  const int xHi = std::min(maxCx, rightX);
  if (topZ >= minCz && topZ <= maxCz) {
    for (int cx = xLo; cx <= xHi; ++cx)
      fn(cx, topZ);
  }
  if (bottomZ >= minCz && bottomZ <= maxCz) {
    for (int cx = xLo; cx <= xHi; ++cx)
      fn(cx, bottomZ);
  }
  const int zLo = std::max(minCz, topZ + 1);
  const int zHi = std::min(maxCz, bottomZ - 1);
  if (leftX >= minCx && leftX <= maxCx) {
    for (int cz = zLo; cz <= zHi; ++cz)
      fn(leftX, cz);
  }
  if (rightX >= minCx && rightX <= maxCx) {
    for (int cz = zLo; cz <= zHi; ++cz)
      fn(rightX, cz);
  }
}

bool parseSignedIntStrict(std::string_view text, int &out) noexcept {
  if (text.empty())
    return false;
  std::size_t idx = 0;
  bool neg = false;
  if (text[0] == '-') {
    neg = true;
    idx = 1;
  }
  if (idx >= text.size())
    return false;
  std::int64_t val = 0;
  for (; idx < text.size(); ++idx) {
    const char c = text[idx];
    if (c < '0' || c > '9')
      return false;
    val = val * 10 + (c - '0');
    if (val > std::numeric_limits<int>::max() + (neg ? 1LL : 0LL))
      return false;
  }
  out = static_cast<int>(neg ? -val : val);
  return true;
}

} // namespace

namespace detail {
void initPoiStateTable() { std::call_once(gPoiStateInitOnce, buildPoiStateTableImpl); }
} // namespace detail

void ensurePoiStateTable() {
  if (detail::gPoiStateCount == 0)
    detail::initPoiStateTable();
}

const PoiTypeSpec &poiTypeSpec(PoiTypeId id) {
  const auto index = static_cast<std::size_t>(id);
  if (index >= kPoiTypeSpecs.size())
    return kPoiTypeSpecs[0];
  return kPoiTypeSpecs[index];
}

PoiTypeId poiTypeFromName(std::string_view name) {
  if (name.empty())
    return PoiTypeId::None;
  const bool hasNs = name.find(':') != std::string_view::npos;
  for (std::size_t i = 1; i < kPoiTypeSpecs.size(); ++i) {
    const std::string_view specName = kPoiTypeSpecs[i].name;
    if (hasNs) {
      if (specName == name)
        return kPoiTypeSpecs[i].id;
    } else {
      if (specName.substr(10) == name) // strip "minecraft:"
        return kPoiTypeSpecs[i].id;
    }
  }
  return PoiTypeId::None;
}

bool paletteHasAnyPoi(std::span<const BlockState::Id> palette) noexcept {
  ensurePoiStateTable();
  for (BlockState::Id sid : palette) {
    if (fastPoiTypeForState(sid) != PoiTypeId::None)
      return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// PoiSection
// ---------------------------------------------------------------------------

std::optional<std::size_t>
PoiSection::findIndex(std::uint16_t localPos) const noexcept {
  if (!indexByLocal.empty()) {
    if (auto it = indexByLocal.find(localPos); it != indexByLocal.end())
      return static_cast<std::size_t>(it->second);
    return std::nullopt;
  }
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].localPos() == localPos)
      return i;
  }
  return std::nullopt;
}

bool PoiSection::add(std::uint16_t localPos, PoiTypeId type,
                     std::uint8_t freeTickets, bool *replacedMismatch) {
  if (replacedMismatch)
    *replacedMismatch = false;
  if (type == PoiTypeId::None)
    return false;
  const auto typeIndex = static_cast<std::size_t>(type) - 1u;
  if (typeIndex >= kPoiTypeCount)
    return false;

  if (auto existingIdx = findIndex(localPos)) {
    PackedPoiEntry &existing = entries[*existingIdx];
    if (existing.type() == type)
      return false;
    if (replacedMismatch)
      *replacedMismatch = true;
    const auto oldIndex = static_cast<std::size_t>(existing.type()) - 1u;
    if (--typeCounts[oldIndex] == 0)
      typeMask &= ~poiTypeMask(existing.type());
    existing = PackedPoiEntry::make(localPos, type, freeTickets);
    ++typeCounts[typeIndex];
    typeMask |= poiTypeMask(type);
    return true;
  }

  const auto newIdx = static_cast<std::uint16_t>(entries.size());
  entries.push_back(PackedPoiEntry::make(localPos, type, freeTickets));
  if (!indexByLocal.empty()) {
    indexByLocal[localPos] = newIdx;
  } else if (entries.size() > kLinearScanLimit) {
    for (std::size_t i = 0; i < entries.size(); ++i)
      indexByLocal[entries[i].localPos()] = static_cast<std::uint16_t>(i);
  }
  ++typeCounts[typeIndex];
  typeMask |= poiTypeMask(type);
  return true;
}

bool PoiSection::remove(std::uint16_t localPos, PoiTypeId *removedType) {
  auto idxOpt = findIndex(localPos);
  if (!idxOpt)
    return false;
  const std::size_t idx = *idxOpt;
  const PoiTypeId oldType = entries[idx].type();
  if (removedType)
    *removedType = oldType;

  const auto oldTypeIndex = static_cast<std::size_t>(oldType) - 1u;
  if (oldTypeIndex < kPoiTypeCount && --typeCounts[oldTypeIndex] == 0)
    typeMask &= ~poiTypeMask(oldType);

  const std::size_t lastIdx = entries.size() - 1u;
  if (!indexByLocal.empty())
    indexByLocal.erase(localPos);
  if (idx != lastIdx) {
    const PackedPoiEntry moved = entries[lastIdx];
    entries[idx] = moved;
    if (!indexByLocal.empty())
      indexByLocal[moved.localPos()] = static_cast<std::uint16_t>(idx);
  }
  entries.pop_back();
  if (!indexByLocal.empty() && entries.size() <= kLinearScanLimit / 2)
    indexByLocal.clear();
  return true;
}

void PoiSection::clear() noexcept {
  typeMask = 0;
  typeCounts.fill(0);
  entries.clear();
  indexByLocal.clear();
}

bool PoiSection::matchesOccupancy(PackedPoiEntry entry,
                                  PoiOccupancy occupancy) noexcept {
  switch (occupancy) {
  case PoiOccupancy::Any:
    return true;
  case PoiOccupancy::HasSpace:
    return entry.freeTickets() > 0;
  case PoiOccupancy::IsOccupied: {
    const std::uint8_t maxTickets = poiTypeSpec(entry.type()).maxTickets;
    return entry.freeTickets() != maxTickets;
  }
  }
  return false;
}

PoiSectionBitset
PoiChunkColumn::candidateSectionMask(std::uint32_t queryTypeMask) const noexcept {
  PoiSectionBitset result{};
  std::uint32_t activeTypes = typeMask & queryTypeMask;
  if (activeTypes == 0)
    return result;
  // Fast single-bit path (nether_portal, home, lightning_rod, etc.)
  if (std::has_single_bit(activeTypes))
    return sectionMasksByType[static_cast<std::size_t>(
        std::countr_zero(activeTypes))];
  while (activeTypes != 0) {
    const unsigned bit = static_cast<unsigned>(std::countr_zero(activeTypes));
    result |= sectionMasksByType[bit];
    activeTypes &= activeTypes - 1u;
  }
  return result;
}

bool PoiChunkColumn::hasCandidateSection(std::uint32_t queryTypeMask,
                                         int sectionIndex) const noexcept {
  if (sectionIndex < 0 ||
      static_cast<std::size_t>(sectionIndex) >= kPoiMaxSections)
    return false;
  std::uint32_t activeTypes = typeMask & queryTypeMask;
  while (activeTypes != 0) {
    const unsigned bit = static_cast<unsigned>(std::countr_zero(activeTypes));
    if (sectionMasksByType[bit].test(sectionIndex))
      return true;
    activeTypes &= activeTypes - 1u;
  }
  return false;
}

std::uint32_t
PoiChunkColumn::candidateSections(std::uint32_t queryTypeMask) const noexcept {
  return static_cast<std::uint32_t>(
      candidateSectionMask(queryTypeMask).words[0] & 0xFFFFFFFFu);
}

// ---------------------------------------------------------------------------
// PoiChunkCodec (Vanilla 26.1 poi/r.x.z.mca)
// ---------------------------------------------------------------------------

DecodedPoiChunk decodePoiChunk(std::span<const std::uint8_t> nbtBytes,
                               int minSectionY, int maxSectionYInclusive) {
  DecodedPoiChunk out;
  // Matches 26.1 SectionStorage.PackedChunk.parse (SectionStorage.java:310):
  // 1945 is the default fallback ONLY when DataVersion is absent; any
  // non-negative DataVersion <= 4786 (including < 1945) is upgraded through
  // ReorganizePoi (<1946), PoiTypeRenameFix (<2209), ForcePoiRebuild (<2218),
  // and PoiTypeRemoveFix (<3097).
  constexpr int kDefaultMissingPoiDataVersion = 1945;
  constexpr int kCurrentPoiDataVersion = 4786;
  try {
    const nbt::RootTag root = nbt::parseRoot(nbtBytes);
    if (!root.value.isCompound()) {
      out.status = DecodedPoiChunk::Status::Corrupt;
      out.detail = "poi chunk root is not a compound";
      return out;
    }
    int sourceVersion = kDefaultMissingPoiDataVersion;
    bool missingDataVersion = false;
    if (const nbt::Tag *dv = root.value.get("DataVersion")) {
      if (!dv->isInt()) {
        out.status = DecodedPoiChunk::Status::Corrupt;
        out.detail = "poi chunk DataVersion is not an integer";
        return out;
      }
      sourceVersion = static_cast<int>(dv->asNumber());
    } else {
      missingDataVersion = true;
    }
    out.sourceDataVersion = sourceVersion;
    if (sourceVersion < 0 || sourceVersion > kCurrentPoiDataVersion) {
      out.status = DecodedPoiChunk::Status::Unsupported;
      out.detail =
          "unsupported poi chunk DataVersion: " + std::to_string(sourceVersion);
      return out;
    }
    out.upgraded = missingDataVersion || sourceVersion < kCurrentPoiDataVersion;
    out.dataVersion = kCurrentPoiDataVersion;

    auto parseRecordsList = [&](const std::vector<nbt::Tag> &recordsList,
                                DecodedPoiSection &decodedSec) -> bool {
      decodedSec.entries.reserve(recordsList.size());
      for (const nbt::Tag &recTag : recordsList) {
        if (!recTag.isCompound()) {
          out.status = DecodedPoiChunk::Status::Corrupt;
          out.detail = "poi record entry is not a compound";
          return false;
        }
        const nbt::Tag *posTag = recTag.get("pos");
        const nbt::Tag *typeTag = recTag.get("type");
        if (!posTag || !posTag->isIntArray() || posTag->asInts().size() != 3 ||
            !typeTag || !typeTag->isString()) {
          out.status = DecodedPoiChunk::Status::Corrupt;
          out.detail = "poi record malformed pos or type";
          return false;
        }
        std::string_view typeName = typeTag->asStringView();
        // 26.1 PoiTypeRemoveFix (v3097): strip obsolete unemployed/nitwit records.
        if (sourceVersion < 3097 &&
            (typeName == "minecraft:unemployed" || typeName == "unemployed" ||
             typeName == "minecraft:nitwit" || typeName == "nitwit")) {
          continue;
        }
        // 26.1 PoiTypeRenameFix (v2209): rename bee_hive -> beehive.
        if (sourceVersion < 2209 &&
            (typeName == "minecraft:bee_hive" || typeName == "bee_hive")) {
          typeName = "minecraft:beehive";
        }
        const PoiTypeId poiType = poiTypeFromName(typeName);
        if (poiType == PoiTypeId::None) {
          out.status = DecodedPoiChunk::Status::Unsupported;
          out.detail = "unsupported poi type: " + std::string(typeName);
          return false;
        }
        int freeTickets = 0;
        if (const nbt::Tag *ftTag = recTag.get("free_tickets")) {
          if (!ftTag->isInt()) {
            out.status = DecodedPoiChunk::Status::Corrupt;
            out.detail = "poi record free_tickets is not an integer";
            return false;
          }
          freeTickets = static_cast<int>(ftTag->asNumber());
        }
        freeTickets = std::clamp(freeTickets, 0, 63);
        const auto &posInts = posTag->asInts();
        const int x = posInts[0];
        const int y = posInts[1];
        const int z = posInts[2];
        const std::uint16_t localPos = static_cast<std::uint16_t>(
            ((y & 15) << 8) | ((z & 15) << 4) | (x & 15));
        decodedSec.entries.push_back(PackedPoiEntry::make(
            localPos, poiType, static_cast<std::uint8_t>(freeTickets)));
      }
      return true;
    };

    const nbt::Tag *sectionsTag = root.value.get("Sections");
    if (!sectionsTag) {
      // 26.1 ReorganizePoi (v1946): pre-1946 saves stored section record lists
      // directly under top-level keys "0".."15" without a "Sections" compound.
      if (sourceVersion < 1946) {
        for (int secY = 0; secY < 16; ++secY) {
          if (secY < minSectionY || secY > maxSectionYInclusive)
            continue;
          const nbt::Tag *legacySec = root.value.get(std::to_string(secY));
          if (!legacySec)
            continue;
          if (!legacySec->isList()) {
            out.status = DecodedPoiChunk::Status::Corrupt;
            out.detail = "legacy poi section entry is not a list";
            return out;
          }
          DecodedPoiSection decodedSec;
          decodedSec.sectionY = secY;
          decodedSec.valid = false; // ForcePoiRebuild (v2218) applies
          if (!parseRecordsList(legacySec->asList(), decodedSec))
            return out;
          out.sections.push_back(std::move(decodedSec));
        }
      }
      out.status = DecodedPoiChunk::Status::Ok;
      return out;
    }
    if (!sectionsTag->isCompound()) {
      out.status = DecodedPoiChunk::Status::Corrupt;
      out.detail = "poi chunk Sections is not a compound";
      return out;
    }

    for (const auto &[secName, secTag] : sectionsTag->asCompound()) {
      int secY = 0;
      if (!parseSignedIntStrict(secName, secY))
        continue;
      if (secY < minSectionY || secY > maxSectionYInclusive)
        continue;
      if (!secTag.isCompound()) {
        out.status = DecodedPoiChunk::Status::Corrupt;
        out.detail = "poi section entry is not a compound";
        return out;
      }

      DecodedPoiSection decodedSec;
      decodedSec.sectionY = secY;
      // 26.1 ForcePoiRebuild (v2218): strips Valid so terrain reconciliation
      // runs while retaining existing records' free_tickets occupancy counts.
      if (const nbt::Tag *validTag = secTag.get("Valid")) {
        if (!validTag->isByte()) {
          out.status = DecodedPoiChunk::Status::Corrupt;
          out.detail = "poi section Valid tag is not a byte";
          return out;
        }
        decodedSec.valid = (sourceVersion >= 2218) && (validTag->asNumber() != 0);
      }

      const nbt::Tag *recordsTag = secTag.get("Records");
      if (!recordsTag || !recordsTag->isList()) {
        out.status = DecodedPoiChunk::Status::Corrupt;
        out.detail = "poi section missing Records list";
        return out;
      }
      if (!parseRecordsList(recordsTag->asList(), decodedSec))
        return out;
      out.sections.push_back(std::move(decodedSec));
    }
    out.status = DecodedPoiChunk::Status::Ok;
    return out;
  } catch (const nbt::Error &err) {
    out.status = DecodedPoiChunk::Status::Corrupt;
    out.detail = err.what();
    return out;
  }
}

std::vector<std::uint8_t> encodePoiChunk(int chunkX, int chunkZ, int minSectionY,
                                         int sectionCount,
                                         const PoiChunkColumn &column) {
  nbt::RootTag root{"", nbt::Tag::makeCompound()};

  nbt::Tag sectionsTag = nbt::Tag::makeCompound();
  const int limit =
      std::min(sectionCount, static_cast<int>(column.sections.size()));
  for (int si = 0; si < limit; ++si) {
    const PoiSection *section = column.sections[static_cast<std::size_t>(si)].get();
    if (!section || (section->empty() && !section->valid))
      continue;
    if (section->empty())
      continue;
    const int secY = minSectionY + si;
    const int baseY = secY * 16;

    nbt::Tag secTag = nbt::Tag::makeCompound();
    secTag.put("Valid", nbt::Tag::makeByte(section->valid ? 1 : 0));

    nbt::Tag recordsTag = nbt::Tag::makeList(10);
    auto &recordsList = recordsTag.asList();
    recordsList.reserve(section->entries.size());
    for (PackedPoiEntry entry : section->entries) {
      const std::uint16_t lp = entry.localPos();
      const int wx = chunkX * 16 + static_cast<int>(lp & 15u);
      const int wy = baseY + static_cast<int>((lp >> 8) & 15u);
      const int wz = chunkZ * 16 + static_cast<int>((lp >> 4) & 15u);

      nbt::Tag rec = nbt::Tag::makeCompound();
      rec.put("pos", nbt::Tag::makeIntArray({wx, wy, wz}));
      rec.put("type", nbt::Tag::makeString(poiTypeSpec(entry.type()).name));
      rec.put("free_tickets", nbt::Tag::makeInt(entry.freeTickets()));
      recordsList.push_back(std::move(rec));
    }
    secTag.put("Records", std::move(recordsTag));
    sectionsTag.put(std::to_string(secY), std::move(secTag));
  }

  root.value.put("Sections", std::move(sectionsTag));
  root.value.put("DataVersion", nbt::Tag::makeInt(4786));
  return nbt::writeRoot(root);
}

DecodedPoiChunk loadPoiChunkFromRegion(const std::filesystem::path &poiDir,
                                       int chunkX, int chunkZ, int minSectionY,
                                       int maxSectionYInclusive) {
  const region::ReadResult raw = region::readChunkNbt(poiDir, chunkX, chunkZ);
  if (raw.status == region::ReadStatus::Missing) {
    DecodedPoiChunk res;
    res.status = DecodedPoiChunk::Status::Missing;
    return res;
  }
  if (raw.status == region::ReadStatus::Unsupported) {
    DecodedPoiChunk res;
    res.status = DecodedPoiChunk::Status::Unsupported;
    res.detail = raw.detail;
    return res;
  }
  if (raw.status != region::ReadStatus::Found) {
    DecodedPoiChunk res;
    res.status = DecodedPoiChunk::Status::Corrupt;
    res.detail = raw.detail;
    return res;
  }
  return decodePoiChunk(raw.nbt, minSectionY, maxSectionYInclusive);
}

void savePoiChunkToRegion(const std::filesystem::path &poiDir, int chunkX,
                          int chunkZ, int minSectionY, int sectionCount,
                          const PoiChunkColumn &column) {
  const std::vector<std::uint8_t> bytes =
      encodePoiChunk(chunkX, chunkZ, minSectionY, sectionCount, column);
  region::writeChunkNbt(poiDir, chunkX, chunkZ, bytes);
}

// ---------------------------------------------------------------------------
// PoiStorage
// ---------------------------------------------------------------------------

PoiStorage::PoiStorage(int minY, int maxY)
    : minY_(minY), maxY_(maxY),
      sectionCount_(std::clamp(((maxY - minY) + 15) / 16, 1,
                               static_cast<int>(kPoiMaxSections))) {
  ensurePoiStateTable();
}

PoiChunkColumn &PoiStorage::getOrCreateColumn(int chunkX, int chunkZ) {
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  diskLoadedChunks_.insert(key);
  PoiChunkColumn &col = columns_[key];
  col.ensureSectionCapacity(sectionCount_);
  return col;
}

const PoiChunkColumn *PoiStorage::ensureChunkLoaded(int chunkX,
                                                    int chunkZ) const noexcept {
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  if (const auto it = columns_.find(key); it != columns_.end())
    return &it->second;
  if (!chunkLoader_)
    return nullptr;
  try {
    if (!diskLoadedChunks_.insert(key).second)
      return nullptr;
    DecodedPoiChunk decoded = chunkLoader_(chunkX, chunkZ);
    if (decoded.status != DecodedPoiChunk::Status::Ok)
      return nullptr;
    auto &self = const_cast<PoiStorage &>(*this);
    if (!decoded.sections.empty() || decoded.upgraded)
      self.applyDecodedChunk(chunkX, chunkZ, decoded);
    const auto it = columns_.find(key);
    return it != columns_.end() ? &it->second : nullptr;
  } catch (...) {
    return nullptr;
  }
}

bool PoiStorage::flushChunk(int chunkX, int chunkZ) {
  if (!chunkSaver_)
    return false;
  const auto it = columns_.find(chunkKey(chunkX, chunkZ));
  if (it == columns_.end() || !it->second.dirty)
    return true;
  const std::vector<std::uint8_t> bytes =
      encodePoiChunk(chunkX, chunkZ, minSectionY(), sectionCount_, it->second);
  if (!chunkSaver_(chunkX, chunkZ, bytes))
    return false;
  it->second.dirty = false;
  return true;
}

std::size_t PoiStorage::flushDirty() {
  if (!chunkSaver_)
    return 0;
  std::size_t flushed = 0;
  for (const auto &[cx, cz] : dirtyChunks()) {
    if (flushChunk(cx, cz))
      ++flushed;
  }
  return flushed;
}

void PoiStorage::markColumnDirty(int chunkX, int chunkZ, PoiChunkColumn &col) {
  col.dirty = true;
  ++col.revision;
  if (dirtyObserver_)
    dirtyObserver_(chunkX, chunkZ);
}

void PoiStorage::refreshColumnSectionMasks(PoiChunkColumn &col,
                                           int sectionIndex) {
  if (sectionIndex < 0 || sectionIndex >= sectionCount_)
    return;
  const PoiSection *sec = col.sectionAt(sectionIndex);
  if (!sec || sec->empty()) {
    col.nonEmptyMask.reset(sectionIndex);
    for (std::size_t t = 0; t < kPoiTypeCount; ++t) {
      if (col.sectionMasksByType[t].test(sectionIndex)) {
        col.sectionMasksByType[t].reset(sectionIndex);
        if (col.sectionMasksByType[t].none())
          col.typeMask &= ~(std::uint32_t{1} << t);
      }
    }
    if (sec && sec->valid)
      col.validMask.set(sectionIndex);
    else
      col.validMask.reset(sectionIndex);
    return;
  }

  col.nonEmptyMask.set(sectionIndex);
  if (sec->valid)
    col.validMask.set(sectionIndex);
  else
    col.validMask.reset(sectionIndex);

  for (std::size_t t = 0; t < kPoiTypeCount; ++t) {
    const std::uint32_t tBit = std::uint32_t{1} << t;
    if (sec->typeMask & tBit) {
      col.sectionMasksByType[t].set(sectionIndex);
      col.typeMask |= tBit;
    } else if (col.sectionMasksByType[t].test(sectionIndex)) {
      col.sectionMasksByType[t].reset(sectionIndex);
      if (col.sectionMasksByType[t].none())
        col.typeMask &= ~tBit;
    }
  }
}

PoiSection &PoiStorage::getOrCreateSection(PoiChunkColumn &col, int sectionIndex,
                                           bool markValid) {
  col.ensureSectionCapacity(sectionIndex + 1);
  auto &ptr = col.sections[static_cast<std::size_t>(sectionIndex)];
  if (!ptr)
    ptr = std::make_unique<PoiSection>();
  if (markValid && !ptr->valid) {
    ptr->valid = true;
    col.validMask.set(sectionIndex);
  }
  return *ptr;
}

bool PoiStorage::add(PoiPos pos, PoiTypeId type) {
  return addWithTickets(pos, type, poiTypeSpec(type).maxTickets);
}

bool PoiStorage::addWithTickets(PoiPos pos, PoiTypeId type,
                                std::uint8_t freeTickets) {
  if (type == PoiTypeId::None || pos.y < minY_ || pos.y >= maxY_)
    return false;
  const int cx = pos.x >> 4;
  const int cz = pos.z >> 4;
  const int si = sectionIndexForY(pos.y);
  if (si < 0 || si >= sectionCount_)
    return false;
  (void)ensureChunkLoaded(cx, cz);
  PoiChunkColumn &col = getOrCreateColumn(cx, cz);
  PoiSection &sec = getOrCreateSection(col, si, true);
  const std::uint16_t lp = localPosFor(pos, si);
  if (!sec.add(lp, type, freeTickets))
    return false;
  refreshColumnSectionMasks(col, si);
  if ((poiTypeMask(type) & kVillagePoiMask) != 0)
    villageDistanceDirty_ = true;
  markColumnDirty(cx, cz, col);
  return true;
}

bool PoiStorage::remove(PoiPos pos) {
  if (pos.y < minY_ || pos.y >= maxY_)
    return false;
  const int cx = pos.x >> 4;
  const int cz = pos.z >> 4;
  const int si = sectionIndexForY(pos.y);
  if (si < 0 || si >= sectionCount_)
    return false;
  (void)ensureChunkLoaded(cx, cz);
  auto colIt = columns_.find(chunkKey(cx, cz));
  if (colIt == columns_.end())
    return false;
  PoiChunkColumn *col = &colIt->second;
  PoiSection *sec = col->sectionAt(si);
  if (!sec || !sec->remove(localPosFor(pos, si)))
    return false;
  refreshColumnSectionMasks(*col, si);
  villageDistanceDirty_ = true;
  markColumnDirty(cx, cz, *col);
  return true;
}

void PoiStorage::onBlockStateChange(PoiPos pos, BlockState::Id oldStateId,
                                    BlockState::Id newStateId) {
  const PoiTypeId oldPoi = fastPoiTypeForState(oldStateId);
  const PoiTypeId newPoi = fastPoiTypeForState(newStateId);
  if (oldPoi == newPoi)
    return;
  if (oldPoi != PoiTypeId::None)
    remove(pos);
  if (newPoi != PoiTypeId::None)
    add(pos, newPoi);
}

bool PoiStorage::isSectionValid(int chunkX, int chunkZ,
                                int sectionIndex) const noexcept {
  if (sectionIndex < 0 || sectionIndex >= sectionCount_)
    return false;
  const PoiChunkColumn *col = findColumn(chunkX, chunkZ);
  return col != nullptr && col->validMask.test(sectionIndex);
}

void PoiStorage::markSectionValidEmpty(int chunkX, int chunkZ,
                                       int sectionIndex) {
  if (sectionIndex < 0 || sectionIndex >= sectionCount_)
    return;
  auto colIt = columns_.find(chunkKey(chunkX, chunkZ));
  if (colIt == columns_.end())
    return;
  PoiChunkColumn *col = &colIt->second;
  if (PoiSection *sec = col->sectionAt(sectionIndex)) {
    const bool changed = !sec->empty() || !sec->valid;
    if (!sec->empty()) {
      sec->clear();
      villageDistanceDirty_ = true;
    }
    sec->valid = true;
    refreshColumnSectionMasks(*col, sectionIndex);
    if (changed)
      markColumnDirty(chunkX, chunkZ, *col);
  } else {
    col->validMask.set(sectionIndex);
  }
}

void PoiStorage::reconcileSectionFromScan(
    int chunkX, int chunkZ, int sectionIndex,
    std::span<const std::pair<std::uint16_t, PoiTypeId>> found,
    bool markDirtyOnChange) {
  if (sectionIndex < 0 || sectionIndex >= sectionCount_)
    return;
  if (found.empty()) {
    markSectionValidEmpty(chunkX, chunkZ, sectionIndex);
    return;
  }

  PoiChunkColumn &col = getOrCreateColumn(chunkX, chunkZ);
  PoiSection &sec = getOrCreateSection(col, sectionIndex, false);

  // Retain freeTickets for unchanged positions/types, matching PoiSection.refresh.
  std::vector<PackedPoiEntry> previousEntries = std::move(sec.entries);
  sec.clear();
  for (const auto &[lp, type] : found) {
    if (type == PoiTypeId::None)
      continue;
    std::uint8_t tickets = poiTypeSpec(type).maxTickets;
    for (PackedPoiEntry old : previousEntries) {
      if (old.localPos() == lp && old.type() == type) {
        tickets = old.freeTickets();
        break;
      }
    }
    sec.add(lp, type, tickets);
  }
  sec.valid = true;
  refreshColumnSectionMasks(col, sectionIndex);
  villageDistanceDirty_ = true;
  if (markDirtyOnChange)
    markColumnDirty(chunkX, chunkZ, col);
}

void PoiStorage::applyDecodedChunk(int chunkX, int chunkZ,
                                   const DecodedPoiChunk &decoded) {
  if (decoded.status != DecodedPoiChunk::Status::Ok ||
      (decoded.sections.empty() && !decoded.upgraded))
    return;
  PoiChunkColumn &col = getOrCreateColumn(chunkX, chunkZ);
  const int minSecY = minSectionY();
  for (const DecodedPoiSection &dsec : decoded.sections) {
    const int si = dsec.sectionY - minSecY;
    if (si < 0 || si >= sectionCount_)
      continue;
    auto sec = std::make_unique<PoiSection>();
    sec->valid = dsec.valid;
    for (PackedPoiEntry entry : dsec.entries) {
      sec->add(entry.localPos(), entry.type(), entry.freeTickets());
    }
    col.sections[static_cast<std::size_t>(si)] = std::move(sec);
    refreshColumnSectionMasks(col, si);
  }
  col.dirty = false;
  diskLoadedChunks_.insert(chunkKey(chunkX, chunkZ));
  villageDistanceDirty_ = true;
  if (decoded.upgraded)
    markColumnDirty(chunkX, chunkZ, col);
}

void PoiStorage::removeChunk(int chunkX, int chunkZ) {
  const std::uint64_t key = chunkKey(chunkX, chunkZ);
  if (chunkSaver_) {
    if (auto it = columns_.find(key); it != columns_.end() && it->second.dirty)
      (void)flushChunk(chunkX, chunkZ);
  }
  columns_.erase(key);
  diskLoadedChunks_.erase(key);
  villageDistanceDirty_ = true;
}

void PoiStorage::clear() {
  columns_.clear();
  diskLoadedChunks_.clear();
  villageDistances_.clear();
  villageDistanceDirty_ = true;
}

const PoiChunkColumn *PoiStorage::findColumn(int chunkX,
                                             int chunkZ) const noexcept {
  const auto it = columns_.find(chunkKey(chunkX, chunkZ));
  return it != columns_.end() ? &it->second : nullptr;
}

bool PoiStorage::exists(PoiPos pos, std::uint32_t typeMask) const noexcept {
  const PoiTypeId type = getType(pos);
  return type != PoiTypeId::None && (poiTypeMask(type) & typeMask) != 0;
}

bool PoiStorage::existsAtPosition(PoiTypeId type, PoiPos pos) const noexcept {
  return getType(pos) == type;
}

PoiTypeId PoiStorage::getType(PoiPos pos) const noexcept {
  if (pos.y < minY_ || pos.y >= maxY_)
    return PoiTypeId::None;
  const PoiChunkColumn *col = ensureChunkLoaded(pos.x >> 4, pos.z >> 4);
  if (!col)
    return PoiTypeId::None;
  const int si = sectionIndexForY(pos.y);
  if (si < 0 || si >= sectionCount_ || !col->nonEmptyMask.test(si))
    return PoiTypeId::None;
  const PoiSection *sec = col->sectionAt(si);
  if (!sec)
    return PoiTypeId::None;
  if (auto idx = sec->findIndex(localPosFor(pos, si)))
    return sec->entries[*idx].type();
  return PoiTypeId::None;
}

std::uint8_t PoiStorage::freeTickets(PoiPos pos) const noexcept {
  if (pos.y < minY_ || pos.y >= maxY_)
    return 0;
  const PoiChunkColumn *col = ensureChunkLoaded(pos.x >> 4, pos.z >> 4);
  if (!col)
    return 0;
  const int si = sectionIndexForY(pos.y);
  if (si < 0 || si >= sectionCount_)
    return 0;
  const PoiSection *sec = col->sectionAt(si);
  if (!sec)
    return 0;
  if (auto idx = sec->findIndex(localPosFor(pos, si)))
    return sec->entries[*idx].freeTickets();
  return 0;
}

bool PoiStorage::acquireTicket(PoiPos pos) {
  if (pos.y < minY_ || pos.y >= maxY_)
    return false;
  (void)ensureChunkLoaded(pos.x >> 4, pos.z >> 4);
  auto colIt = columns_.find(chunkKey(pos.x >> 4, pos.z >> 4));
  if (colIt == columns_.end())
    return false;
  PoiChunkColumn *col = &colIt->second;
  const int si = sectionIndexForY(pos.y);
  if (si < 0 || si >= sectionCount_)
    return false;
  PoiSection *sec = col->sectionAt(si);
  if (!sec)
    return false;
  auto idx = sec->findIndex(localPosFor(pos, si));
  if (!idx)
    return false;
  PackedPoiEntry &entry = sec->entries[*idx];
  const std::uint8_t ft = entry.freeTickets();
  if (ft == 0)
    return false;
  entry.setFreeTickets(static_cast<std::uint8_t>(ft - 1u));
  if ((poiTypeMask(entry.type()) & kVillagePoiMask) != 0)
    villageDistanceDirty_ = true;
  markColumnDirty(pos.x >> 4, pos.z >> 4, *col);
  return true;
}

bool PoiStorage::releaseTicket(PoiPos pos) {
  if (pos.y < minY_ || pos.y >= maxY_)
    return false;
  (void)ensureChunkLoaded(pos.x >> 4, pos.z >> 4);
  auto colIt = columns_.find(chunkKey(pos.x >> 4, pos.z >> 4));
  if (colIt == columns_.end())
    return false;
  PoiChunkColumn *col = &colIt->second;
  const int si = sectionIndexForY(pos.y);
  if (si < 0 || si >= sectionCount_)
    return false;
  PoiSection *sec = col->sectionAt(si);
  if (!sec)
    return false;
  auto idx = sec->findIndex(localPosFor(pos, si));
  if (!idx)
    return false;
  PackedPoiEntry &entry = sec->entries[*idx];
  const std::uint8_t ft = entry.freeTickets();
  const std::uint8_t maxT = poiTypeSpec(entry.type()).maxTickets;
  if (ft >= maxT)
    return false;
  entry.setFreeTickets(static_cast<std::uint8_t>(ft + 1u));
  if ((poiTypeMask(entry.type()) & kVillagePoiMask) != 0)
    villageDistanceDirty_ = true;
  markColumnDirty(pos.x >> 4, pos.z >> 4, *col);
  return true;
}

std::optional<PoiPos>
PoiStorage::take(PoiPos center, int radius, std::uint32_t typeMask,
                 const std::function<bool(PoiTypeId, PoiPos)> &filter) {
  collectInRange(center, radius, typeMask, PoiOccupancy::HasSpace,
                 scratchMatches_);
  for (const PoiMatch &m : scratchMatches_) {
    if (!filter || filter(m.type, m.pos)) {
      if (acquireTicket(m.pos))
        return m.pos;
    }
  }
  return std::nullopt;
}

bool PoiStorage::hasDirtyChunks() const noexcept {
  for (const auto &[key, col] : columns_) {
    (void)key;
    if (col.dirty)
      return true;
  }
  return false;
}

std::vector<std::pair<int, int>> PoiStorage::dirtyChunks() const {
  std::vector<std::pair<int, int>> out;
  for (const auto &[key, col] : columns_) {
    if (col.dirty) {
      out.emplace_back(static_cast<int>(static_cast<std::int32_t>(key >> 32)),
                       static_cast<int>(static_cast<std::int32_t>(key)));
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

void PoiStorage::clearChunkDirty(int chunkX, int chunkZ) noexcept {
  if (auto colIt = columns_.find(chunkKey(chunkX, chunkZ));
      colIt != columns_.end())
    colIt->second.dirty = false;
}

void PoiStorage::collectInChunk(int chunkX, int chunkZ, std::uint32_t typeMask,
                                PoiOccupancy occupancy,
                                std::vector<PoiMatch> &out) const {
  const PoiChunkColumn *col = ensureChunkLoaded(chunkX, chunkZ);
  if (!col)
    return;
  col->candidateSectionMask(typeMask).forEachSetBit([&](int si) {
    const PoiSection *sec = col->sectionAt(si);
    if (!sec)
      return;
    for (PackedPoiEntry entry : sec->entries) {
      if ((poiTypeMask(entry.type()) & typeMask) == 0)
        continue;
      if (!PoiSection::matchesOccupancy(entry, occupancy))
        continue;
      out.push_back(PoiMatch{worldPosFor(chunkX, chunkZ, si, entry.localPos()),
                             entry.type(), entry.freeTickets()});
    }
  });
}

void PoiStorage::enqueueColumnCandidateSections(
    int chunkX, int chunkZ, const PoiChunkColumn &col, std::uint32_t typeMask,
    PoiPos center, std::vector<QueuedSection> &queue) const {
  col.candidateSectionMask(typeMask).forEachSetBit([&](int si) {
    const PoiSection *sec = col.sectionAt(si);
    if (!sec)
      return;
    const std::int64_t d2 =
        minSectionDistSq(center, chunkX, sectionBaseY(si), chunkZ);
    queue.push_back(QueuedSection{d2, chunkX, chunkZ,
                                  static_cast<std::uint16_t>(si), sec});
    std::push_heap(queue.begin(), queue.end(),
                   [](const QueuedSection &a, const QueuedSection &b) {
                     return a.minDistSq > b.minDistSq;
                   });
  });
}

void PoiStorage::collectInSquare(PoiPos center, int radius,
                                 std::uint32_t typeMask,
                                 PoiOccupancy occupancy,
                                 std::vector<PoiMatch> &out) const {
  out.clear();
  if (radius < 0 || (columns_.empty() && !chunkLoader_) || typeMask == 0)
    return;
  const int minCx = (center.x - radius) >> 4;
  const int maxCx = (center.x + radius) >> 4;
  const int minCz = (center.z - radius) >> 4;
  const int maxCz = (center.z + radius) >> 4;
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
      if (!col)
        continue;
      col->candidateSectionMask(typeMask).forEachSetBit([&](int si) {
        const PoiSection *sec = col->sectionAt(si);
        if (!sec)
          return;
        for (PackedPoiEntry entry : sec->entries) {
          if ((poiTypeMask(entry.type()) & typeMask) == 0 ||
              !PoiSection::matchesOccupancy(entry, occupancy))
            continue;
          const PoiPos p = worldPosFor(cx, cz, si, entry.localPos());
          if (std::abs(p.x - center.x) <= radius &&
              std::abs(p.z - center.z) <= radius) {
            out.push_back(PoiMatch{p, entry.type(), entry.freeTickets()});
          }
        }
      });
    }
  }
}

void PoiStorage::collectInRange(PoiPos center, int radius,
                                std::uint32_t typeMask,
                                PoiOccupancy occupancy,
                                std::vector<PoiMatch> &out) const {
  out.clear();
  if (radius < 0 || (columns_.empty() && !chunkLoader_) || typeMask == 0)
    return;
  const std::int64_t rSq =
      static_cast<std::int64_t>(radius) * static_cast<std::int64_t>(radius);
  const int minCx = (center.x - radius) >> 4;
  const int maxCx = (center.x + radius) >> 4;
  const int minCz = (center.z - radius) >> 4;
  const int maxCz = (center.z + radius) >> 4;
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      if (minChunkHorizDistSq(center, cx, cz) > rSq)
        continue;
      const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
      if (!col)
        continue;
      col->candidateSectionMask(typeMask).forEachSetBit([&](int si) {
        if (minSectionDistSq(center, cx, sectionBaseY(si), cz) > rSq)
          return;
        const PoiSection *sec = col->sectionAt(si);
        if (!sec)
          return;
        for (PackedPoiEntry entry : sec->entries) {
          if ((poiTypeMask(entry.type()) & typeMask) == 0 ||
              !PoiSection::matchesOccupancy(entry, occupancy))
            continue;
          const PoiPos p = worldPosFor(cx, cz, si, entry.localPos());
          if (distSq64(center, p) <= rSq)
            out.push_back(PoiMatch{p, entry.type(), entry.freeTickets()});
        }
      });
    }
  }
}

std::size_t PoiStorage::countInRange(PoiPos center, int radius,
                                     std::uint32_t typeMask,
                                     PoiOccupancy occupancy) const {
  if (radius < 0 || (columns_.empty() && !chunkLoader_) || typeMask == 0)
    return 0;
  std::size_t count = 0;
  const std::int64_t rSq =
      static_cast<std::int64_t>(radius) * static_cast<std::int64_t>(radius);
  const int minCx = (center.x - radius) >> 4;
  const int maxCx = (center.x + radius) >> 4;
  const int minCz = (center.z - radius) >> 4;
  const int maxCz = (center.z + radius) >> 4;
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      if (minChunkHorizDistSq(center, cx, cz) > rSq)
        continue;
      const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
      if (!col)
        continue;
      col->candidateSectionMask(typeMask).forEachSetBit([&](int si) {
        if (minSectionDistSq(center, cx, sectionBaseY(si), cz) > rSq)
          return;
        const PoiSection *sec = col->sectionAt(si);
        if (!sec)
          return;
        for (PackedPoiEntry entry : sec->entries) {
          if ((poiTypeMask(entry.type()) & typeMask) == 0 ||
              !PoiSection::matchesOccupancy(entry, occupancy))
            continue;
          const PoiPos p = worldPosFor(cx, cz, si, entry.localPos());
          if (distSq64(center, p) <= rSq)
            ++count;
        }
      });
    }
  }
  return count;
}

std::optional<PoiPos> PoiStorage::findFirst(PoiPos center, int radius,
                                            std::uint32_t typeMask,
                                            PoiOccupancy occupancy,
                                            const PosFilter &filter) const {
  if (radius < 0 || (columns_.empty() && !chunkLoader_) || typeMask == 0)
    return std::nullopt;
  const std::int64_t rSq =
      static_cast<std::int64_t>(radius) * static_cast<std::int64_t>(radius);
  const int minCx = (center.x - radius) >> 4;
  const int maxCx = (center.x + radius) >> 4;
  const int minCz = (center.z - radius) >> 4;
  const int maxCz = (center.z + radius) >> 4;
  for (int cz = minCz; cz <= maxCz; ++cz) {
    for (int cx = minCx; cx <= maxCx; ++cx) {
      if (minChunkHorizDistSq(center, cx, cz) > rSq)
        continue;
      const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
      if (!col)
        continue;
      const PoiSectionBitset secMask = col->candidateSectionMask(typeMask);
      for (std::size_t w = 0; w < kPoiMaskWords; ++w) {
        std::uint64_t bits = secMask.words[w];
        const int base = static_cast<int>(w * 64u);
        while (bits != 0) {
          const int si = base + std::countr_zero(bits);
          bits &= bits - 1u;
          if (minSectionDistSq(center, cx, sectionBaseY(si), cz) > rSq)
            continue;
          const PoiSection *sec = col->sectionAt(si);
          if (!sec)
            continue;
          for (PackedPoiEntry entry : sec->entries) {
            if ((poiTypeMask(entry.type()) & typeMask) == 0 ||
                !PoiSection::matchesOccupancy(entry, occupancy))
              continue;
            const PoiPos p = worldPosFor(cx, cz, si, entry.localPos());
            if (distSq64(center, p) <= rSq && (!filter || filter(p)))
              return p;
          }
        }
      }
    }
  }
  return std::nullopt;
}

std::optional<PoiMatch>
PoiStorage::findClosestWithType(PoiPos center, int radius,
                                std::uint32_t typeMask, PoiOccupancy occupancy,
                                const PosFilter &filter) const {
  if (radius < 0 || (columns_.empty() && !chunkLoader_) || typeMask == 0)
    return std::nullopt;
  const std::int64_t rSq =
      static_cast<std::int64_t>(radius) * static_cast<std::int64_t>(radius);
  const int minCx = (center.x - radius) >> 4;
  const int maxCx = (center.x + radius) >> 4;
  const int minCz = (center.z - radius) >> 4;
  const int maxCz = (center.z + radius) >> 4;
  const int originCx = center.x >> 4;
  const int originCz = center.z >> 4;
  const int ringMax = std::max(
      {originCx - minCx, maxCx - originCx, originCz - minCz, maxCz - originCz});
  const int clampedY = std::clamp(center.y, minY_, maxY_ - 1);
  const std::int64_t minWorldYDistSq =
      static_cast<std::int64_t>(center.y - clampedY) * (center.y - clampedY);

  auto &sectionHeap = scratchSections_;
  sectionHeap.clear();
  auto secGreater = [](const QueuedSection &a, const QueuedSection &b) {
    return a.minDistSq > b.minDistSq;
  };
  bool hasBest = false;
  SphereCandidate best{};

  auto drainCloserThan = [&](std::int64_t nextRingDistSq) {
    while (!sectionHeap.empty() &&
           sectionHeap.front().minDistSq <= nextRingDistSq) {
      if (hasBest && sectionHeap.front().minDistSq > best.distSq)
        return true;
      std::pop_heap(sectionHeap.begin(), sectionHeap.end(), secGreater);
      const QueuedSection q = sectionHeap.back();
      sectionHeap.pop_back();
      for (PackedPoiEntry entry : q.section->entries) {
        if ((poiTypeMask(entry.type()) & typeMask) == 0 ||
            !PoiSection::matchesOccupancy(entry, occupancy))
          continue;
        const PoiPos p =
            worldPosFor(q.chunkX, q.chunkZ, q.sectionIndex, entry.localPos());
        const std::int64_t d2 = distSq64(center, p);
        if (d2 > rSq)
          continue;
        const SphereCandidate cand{
            d2,
            q.chunkZ,
            q.chunkX,
            q.sectionIndex,
            entry.localPos(),
            PoiMatch{p, entry.type(), entry.freeTickets()}};
        if (hasBest && !sphereLess(cand, best))
          continue;
        if (!filter || filter(p)) {
          best = cand;
          hasBest = true;
        }
      }
    }
    return hasBest &&
           (sectionHeap.empty() ? nextRingDistSq : sectionHeap.front().minDistSq) >
               best.distSq;
  };

  for (int ring = 0; ring <= ringMax; ++ring) {
    const std::int64_t ringMin =
        ringLowerBoundDistSq(center, originCx, originCz, ring, minWorldYDistSq);
    if (ringMin > rSq)
      break;
    if (drainCloserThan(ringMin))
      return best.match;

    forEachChunkInRing(
        originCx, originCz, ring, minCx, maxCx, minCz, maxCz,
        [&](int cx, int cz) {
          const std::int64_t cMin =
              minChunkHorizDistSq(center, cx, cz) + minWorldYDistSq;
          if (cMin > rSq || (hasBest && cMin > best.distSq))
            return;
          const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
          if (!col)
            return;
          col->candidateSectionMask(typeMask).forEachSetBit([&](int si) {
            const std::int64_t sMin =
                minSectionDistSq(center, cx, sectionBaseY(si), cz);
            if (sMin > rSq || (hasBest && sMin > best.distSq))
              return;
            const PoiSection *sec = col->sectionAt(si);
            if (!sec)
              return;
            sectionHeap.push_back(QueuedSection{
                sMin, cx, cz, static_cast<std::uint16_t>(si), sec});
            std::push_heap(sectionHeap.begin(), sectionHeap.end(), secGreater);
          });
        });
  }

  drainCloserThan(std::numeric_limits<std::int64_t>::max());
  if (hasBest)
    return best.match;
  return std::nullopt;
}

std::optional<PoiPos> PoiStorage::findClosest(PoiPos center, int radius,
                                              std::uint32_t typeMask,
                                              PoiOccupancy occupancy,
                                              const PosFilter &filter) const {
  auto res =
      findClosestWithType(center, radius, typeMask, occupancy, filter);
  return res ? std::optional<PoiPos>(res->pos) : std::nullopt;
}

std::vector<PoiMatch> PoiStorage::findClosestN(PoiPos center, int radius,
                                               std::uint32_t typeMask,
                                               PoiOccupancy occupancy,
                                               std::size_t limit,
                                               const PosFilter &filter) const {
  if (limit == 0 || radius < 0 || (columns_.empty() && !chunkLoader_) ||
      typeMask == 0)
    return {};
  collectInRange(center, radius, typeMask, occupancy, scratchMatches_);
  std::vector<SphereCandidate> candidates;
  candidates.reserve(scratchMatches_.size());
  for (const PoiMatch &m : scratchMatches_) {
    if (filter && !filter(m.pos))
      continue;
    const int cx = m.pos.x >> 4;
    const int cz = m.pos.z >> 4;
    const int si = sectionIndexForY(m.pos.y);
    candidates.push_back(SphereCandidate{
        distSq64(center, m.pos), cz, cx, si, localPosFor(m.pos, si), m});
  }
  const std::size_t count = std::min(limit, candidates.size());
  std::partial_sort(candidates.begin(), candidates.begin() + count,
                    candidates.end(), sphereLess);
  std::vector<PoiMatch> out;
  out.reserve(count);
  for (std::size_t i = 0; i < count; ++i)
    out.push_back(candidates[i].match);
  return out;
}

std::optional<PoiPos>
PoiStorage::findClosestPortal(PoiPos center, int radius,
                              const PortalFilter &filter) const {
  constexpr std::uint32_t kPortalMask = poiTypeMask(PoiTypeId::NetherPortal);
  if (radius < 0 || (columns_.empty() && !chunkLoader_))
    return std::nullopt;
  const int minCx = (center.x - radius) >> 4;
  const int maxCx = (center.x + radius) >> 4;
  const int minCz = (center.z - radius) >> 4;
  const int maxCz = (center.z + radius) >> 4;
  const int originCx = center.x >> 4;
  const int originCz = center.z >> 4;
  const int ringMax = std::max(
      {originCx - minCx, maxCx - originCx, originCz - minCz, maxCz - originCz});
  const int clampedY = std::clamp(center.y, minY_, maxY_ - 1);
  const std::int64_t minWorldYDistSq =
      static_cast<std::int64_t>(center.y - clampedY) * (center.y - clampedY);

  auto &sectionHeap = scratchSections_;
  sectionHeap.clear();
  auto secGreater = [](const QueuedSection &a, const QueuedSection &b) {
    return a.minDistSq > b.minDistSq;
  };

  if (!filter) {
    bool hasBest = false;
    PortalCandidate best{};
    auto processSectionsUpTo = [&](std::int64_t limitDistSq) -> bool {
      while (!sectionHeap.empty() &&
             sectionHeap.front().minDistSq <= limitDistSq) {
        if (hasBest && sectionHeap.front().minDistSq > best.distSq)
          return true;
        std::pop_heap(sectionHeap.begin(), sectionHeap.end(), secGreater);
        const QueuedSection q = sectionHeap.back();
        sectionHeap.pop_back();
        for (PackedPoiEntry entry : q.section->entries) {
          if (entry.type() != PoiTypeId::NetherPortal)
            continue;
          const PoiPos p =
              worldPosFor(q.chunkX, q.chunkZ, q.sectionIndex, entry.localPos());
          if (std::abs(p.x - center.x) > radius ||
              std::abs(p.z - center.z) > radius)
            continue;
          const PortalCandidate cand{
              distSq64(center, p), q.chunkZ, q.chunkX, q.sectionIndex,
              entry.localPos(), PoiMatch{p, entry.type(), entry.freeTickets()}};
          if (!hasBest || portalLess(cand, best)) {
            best = cand;
            hasBest = true;
          }
        }
      }
      return hasBest &&
             (sectionHeap.empty() ? limitDistSq
                                  : sectionHeap.front().minDistSq) >
                 best.distSq;
    };

    for (int ring = 0; ring <= ringMax; ++ring) {
      const std::int64_t ringMin = ringLowerBoundDistSq(
          center, originCx, originCz, ring, minWorldYDistSq);
      if (processSectionsUpTo(ringMin))
        return best.match.pos;
      forEachChunkInRing(
          originCx, originCz, ring, minCx, maxCx, minCz, maxCz,
          [&](int cx, int cz) {
            if (hasBest &&
                minChunkHorizDistSq(center, cx, cz) + minWorldYDistSq >
                    best.distSq)
              return;
            const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
            if (!col)
              return;
            col->candidateSectionMask(kPortalMask).forEachSetBit([&](int si) {
              const std::int64_t sMin =
                  minSectionDistSq(center, cx, sectionBaseY(si), cz);
              if (hasBest && sMin > best.distSq)
                return;
              const PoiSection *sec = col->sectionAt(si);
              if (!sec)
                return;
              sectionHeap.push_back(QueuedSection{
                  sMin, cx, cz, static_cast<std::uint16_t>(si), sec});
              std::push_heap(sectionHeap.begin(), sectionHeap.end(), secGreater);
            });
          });
    }
    processSectionsUpTo(std::numeric_limits<std::int64_t>::max());
    return hasBest ? std::optional<PoiPos>(best.match.pos) : std::nullopt;
  }

  // Filtered path: double min-heap guarantees lazy post-filter runs in exact
  // (distSq ASC, y ASC, ...) global order without false early termination.
  std::vector<PortalCandidate> candHeap;
  auto candGreater = [](const PortalCandidate &a, const PortalCandidate &b) {
    return portalLess(b, a);
  };

  auto flushGuaranteedPrefix =
      [&](std::int64_t nextRingDistSq) -> std::optional<PoiPos> {
    while (true) {
      const std::int64_t unexploredMin = std::min(
          nextRingDistSq,
          sectionHeap.empty() ? std::numeric_limits<std::int64_t>::max()
                              : sectionHeap.front().minDistSq);
      while (!candHeap.empty() && candHeap.front().distSq < unexploredMin) {
        std::pop_heap(candHeap.begin(), candHeap.end(), candGreater);
        const PortalCandidate c = candHeap.back();
        candHeap.pop_back();
        if (filter(c.match))
          return c.match.pos;
      }
      if (sectionHeap.empty() || sectionHeap.front().minDistSq > nextRingDistSq)
        break;
      std::pop_heap(sectionHeap.begin(), sectionHeap.end(), secGreater);
      const QueuedSection q = sectionHeap.back();
      sectionHeap.pop_back();
      for (PackedPoiEntry entry : q.section->entries) {
        if (entry.type() != PoiTypeId::NetherPortal)
          continue;
        const PoiPos p =
            worldPosFor(q.chunkX, q.chunkZ, q.sectionIndex, entry.localPos());
        if (std::abs(p.x - center.x) > radius ||
            std::abs(p.z - center.z) > radius)
          continue;
        candHeap.push_back(PortalCandidate{
            distSq64(center, p), q.chunkZ, q.chunkX, q.sectionIndex,
            entry.localPos(), PoiMatch{p, entry.type(), entry.freeTickets()}});
        std::push_heap(candHeap.begin(), candHeap.end(), candGreater);
      }
    }
    return std::nullopt;
  };

  for (int ring = 0; ring <= ringMax; ++ring) {
    const std::int64_t ringMin =
        ringLowerBoundDistSq(center, originCx, originCz, ring, minWorldYDistSq);
    if (auto hit = flushGuaranteedPrefix(ringMin))
      return hit;
    forEachChunkInRing(
        originCx, originCz, ring, minCx, maxCx, minCz, maxCz,
        [&](int cx, int cz) {
          const PoiChunkColumn *col = ensureChunkLoaded(cx, cz);
          if (!col)
            return;
          col->candidateSectionMask(kPortalMask).forEachSetBit([&](int si) {
            const PoiSection *sec = col->sectionAt(si);
            if (!sec)
              return;
            const std::int64_t sMin =
                minSectionDistSq(center, cx, sectionBaseY(si), cz);
            sectionHeap.push_back(QueuedSection{
                sMin, cx, cz, static_cast<std::uint16_t>(si), sec});
            std::push_heap(sectionHeap.begin(), sectionHeap.end(), secGreater);
          });
        });
  }
  return flushGuaranteedPrefix(std::numeric_limits<std::int64_t>::max());
}

namespace {

std::int64_t packVillageSectionKey(int secX, int secY, int secZ) noexcept {
  const std::uint64_t x = static_cast<std::uint64_t>(secX) & 0x3fffffull;
  const std::uint64_t y = static_cast<std::uint64_t>(secY) & 0xfffffull;
  const std::uint64_t z = static_cast<std::uint64_t>(secZ) & 0x3fffffull;
  return static_cast<std::int64_t>((x << 42) | (z << 20) | y);
}

struct VillageBfsNode {
  int x = 0;
  int y = 0;
  int z = 0;
  std::uint8_t dist = 0;
};

} // namespace

void PoiStorage::rebuildVillageDistances() const {
  villageDistances_.clear();
  std::deque<VillageBfsNode> queue;
  const int minSecY = minSectionY();
  for (const auto &[key, col] : columns_) {
    if ((col.typeMask & kVillagePoiMask) == 0)
      continue;
    const int cx = static_cast<int>(static_cast<std::int32_t>(key >> 32));
    const int cz = static_cast<int>(static_cast<std::int32_t>(key));
    col.nonEmptyMask.forEachSetBit([&](int si) {
      const PoiSection *sec = col.sectionAt(si);
      if (!sec)
        return;
      bool hasOccupiedVillage = false;
      for (PackedPoiEntry entry : sec->entries) {
        if ((poiTypeMask(entry.type()) & kVillagePoiMask) != 0 &&
            PoiSection::matchesOccupancy(entry, PoiOccupancy::IsOccupied)) {
          hasOccupiedVillage = true;
          break;
        }
      }
      if (!hasOccupiedVillage)
        return;
      const int sy = minSecY + si;
      const std::int64_t secKey = packVillageSectionKey(cx, sy, cz);
      if (villageDistances_.try_emplace(secKey, std::uint8_t{0}).second) {
        queue.push_back(VillageBfsNode{cx, sy, cz, 0});
      }
    });
  }
  while (!queue.empty()) {
    const VillageBfsNode cur = queue.front();
    queue.pop_front();
    if (cur.dist >= 6)
      continue;
    const std::uint8_t nextDist = static_cast<std::uint8_t>(cur.dist + 1);
    for (int dx = -1; dx <= 1; ++dx) {
      for (int dy = -1; dy <= 1; ++dy) {
        for (int dz = -1; dz <= 1; ++dz) {
          if (dx == 0 && dy == 0 && dz == 0)
            continue;
          const int nx = cur.x + dx;
          const int ny = cur.y + dy;
          const int nz = cur.z + dz;
          const std::int64_t nk = packVillageSectionKey(nx, ny, nz);
          if (villageDistances_.try_emplace(nk, nextDist).second) {
            queue.push_back(VillageBfsNode{nx, ny, nz, nextDist});
          }
        }
      }
    }
  }
  villageDistanceDirty_ = false;
}

int PoiStorage::sectionsToVillage(int secX, int secY, int secZ) const {
  if (villageDistanceDirty_)
    rebuildVillageDistances();
  if (villageDistances_.empty())
    return 7;
  const auto it = villageDistances_.find(packVillageSectionKey(secX, secY, secZ));
  return it != villageDistances_.end() ? static_cast<int>(it->second) : 7;
}

bool PoiStorage::isVillageCenter(int secX, int secY, int secZ) const {
  return sectionsToVillage(secX, secY, secZ) == 0;
}

} // namespace tuff
