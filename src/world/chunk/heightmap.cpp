#include "tuff/world/chunk/heightmap.hpp"

#include "tuff/world/fluid/fluid.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <string>

namespace tuff {
namespace {

bool leavesBlock(const BlockState &state) {
  return state.block().isLeaves();
}

bool matches(HeightmapType type, const BlockState &state) {
  const std::uint8_t flags = blockStateFastFlags(state.id());
  return (flags & (std::uint8_t{1} << static_cast<std::uint8_t>(type))) != 0;
}

// ChunkHeightmaps evaluates all four final maps for one block state. Compute
// the expensive motion/fluid predicates once while preserving each map's
// independent result.
std::array<bool, 4> finalMapMatches(const BlockState &state) {
  const std::uint8_t flags = blockStateFastFlags(state.id());
  return {(flags & (std::uint8_t{1} << 1)) != 0,
          (flags & (std::uint8_t{1} << 3)) != 0,
          (flags & (std::uint8_t{1} << 4)) != 0,
          (flags & (std::uint8_t{1} << 5)) != 0};
}

std::int16_t clampMinFirstAvailable(int value) noexcept {
  constexpr int kMin = std::numeric_limits<std::int16_t>::min();
  constexpr int kMax = std::numeric_limits<std::int16_t>::max();
  if (value <= kMin)
    return static_cast<std::int16_t>(kMin);
  if (value >= kMax)
    return static_cast<std::int16_t>(kMax);
  return static_cast<std::int16_t>(value);
}

} // namespace

std::string_view heightmapSerializationKey(HeightmapType type) {
  switch (type) {
  case HeightmapType::WorldSurfaceWG: return "WORLD_SURFACE_WG";
  case HeightmapType::WorldSurface: return "WORLD_SURFACE";
  case HeightmapType::OceanFloorWG: return "OCEAN_FLOOR_WG";
  case HeightmapType::OceanFloor: return "OCEAN_FLOOR";
  case HeightmapType::MotionBlocking: return "MOTION_BLOCKING";
  case HeightmapType::MotionBlockingNoLeaves:
    return "MOTION_BLOCKING_NO_LEAVES";
  }
  return {};
}

HeightmapUsage heightmapUsage(HeightmapType type) {
  if (type == HeightmapType::WorldSurfaceWG || type == HeightmapType::OceanFloorWG)
    return HeightmapUsage::Worldgen;
  if (type == HeightmapType::OceanFloor) return HeightmapUsage::LiveWorld;
  return HeightmapUsage::Client;
}

bool heightmapSendToClient(HeightmapType type) {
  return heightmapUsage(type) == HeightmapUsage::Client;
}

bool heightmapKeepAfterWorldgen(HeightmapType type) {
  return heightmapUsage(type) != HeightmapUsage::Worldgen;
}

bool heightmapIsLive(HeightmapType type) {
  return heightmapKeepAfterWorldgen(type);
}

bool heightmapMatches(HeightmapType type, const BlockState &state) {
  return tuff::matches(type, state);
}

Heightmap::Heightmap(HeightmapType type, int minY, int height)
    : minY_(static_cast<std::int16_t>(minY)),
      height_(static_cast<std::uint16_t>(height > 0 ? height : 0)),
      bits_(static_cast<std::uint8_t>(
          height <= 0 ? 0 : heightmapBitsForHeight(height))),
      valuesPerLong_(static_cast<std::uint8_t>(bits_ ? 64 / bits_ : 64)),
      mask_(bits_ >= 32 ? ~std::uint32_t{0}
                        : ((std::uint32_t{1} << bits_) - 1u)),
      type_(type) {
  if (height <= 0 || height > kMaxWorldHeight)
    throw std::invalid_argument(
        "heightmap height must be in 1..kMaxWorldHeight (" +
        std::to_string(kMaxWorldHeight) + "): minY=" + std::to_string(minY) +
        " height=" + std::to_string(height));
  if (bits_ < 1 || bits_ > kMaxHeightmapBits)
    throw std::invalid_argument("heightmap bit width out of range: minY=" +
                                std::to_string(minY) + " height=" +
                                std::to_string(height));
  const std::size_t count =
      (256u + static_cast<std::size_t>(valuesPerLong_) - 1u) /
      static_cast<std::size_t>(valuesPerLong_);
  if (count > kInlineWordCapacity)
    throw std::invalid_argument("heightmap word count exceeds inline capacity");
  wordCount_ = static_cast<std::uint16_t>(count);
}

void Heightmap::set(int valueIndex, int value) {
  if (value < 0 || static_cast<unsigned>(value) > mask_)
    throw std::out_of_range("heightmap value exceeds storage width");
  if (bits_ == 9) [[likely]] {
    FixedBitStorage<9, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  }
  switch (bits_) {
  case 1:
    FixedBitStorage<1, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 2:
    FixedBitStorage<2, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 3:
    FixedBitStorage<3, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 4:
    FixedBitStorage<4, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 5:
    FixedBitStorage<5, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 6:
    FixedBitStorage<6, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 7:
    FixedBitStorage<7, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 8:
    FixedBitStorage<8, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 10:
    FixedBitStorage<10, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  case 11:
    FixedBitStorage<11, 256>::setInWords(inlineData_.data(), valueIndex, value);
    return;
  default:
    break;
  }
  const int cell = valueIndex / valuesPerLong_;
  const int bit = (valueIndex % valuesPerLong_) * bits_;
  auto &word = inlineData_[static_cast<std::size_t>(cell)];
  word = (word & ~(static_cast<std::uint64_t>(mask_) << bit)) |
         ((static_cast<std::uint64_t>(value) & mask_) << bit);
}

void Heightmap::setHeight(int x, int z, int height) {
  set(index(x & 15, z & 15), height - minY_);
}

bool Heightmap::raiseHeight(int x, int z, int firstAvailableY) {
  if (firstAvailableY <= firstAvailable(x, z))
    return false;
  setHeight(x, z, firstAvailableY);
  return true;
}

void Heightmap::reset() {
  std::fill_n(inlineData_.data(), wordCount_, std::uint64_t{0});
}

bool Heightmap::matches(const BlockState &state) const {
  return tuff::matches(type_, state);
}

bool Heightmap::update(int localX, int localY, int localZ,
                       const BlockState &state,
                       const HeightmapBlockGetter &getBlock) {
  const int first = firstAvailable(localX, localZ);
  if (localY <= first - 2)
    return false;
  if (matches(state)) {
    if (localY >= first) {
      setHeight(localX, localZ, localY + 1);
      return true;
    }
  } else if (first - 1 == localY) {
    for (int y = localY - 1; y >= minY_; --y) {
      if (matches(getBlock(localX, y, localZ))) {
        setHeight(localX, localZ, y + 1);
        return true;
      }
    }
    setHeight(localX, localZ, minY_);
    return true;
  }
  return false;
}

bool Heightmap::setRawData(std::span<const std::uint64_t> data, int maxY,
                           const HeightmapBlockGetter &getBlock) {
  if (data.size() == wordCount_) {
    std::copy(data.begin(), data.end(), inlineData_.data());
    return true;
  }
  reset();
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      for (int y = maxY - 1; y >= minY_; --y) {
        if (matches(getBlock(x, y, z))) {
          setHeight(x, z, y + 1);
          break;
        }
      }
    }
  }
  return false;
}

ChunkHeightmaps::ChunkHeightmaps(int minY, int height) { init(minY, height); }

ChunkHeightmaps::ChunkHeightmaps(std::array<Heightmap, 4> &&maps) {
  assign(std::move(maps));
}

void ChunkHeightmaps::init(int minY, int height) {
  maps_ = {Heightmap(HeightmapType::WorldSurface, minY, height),
           Heightmap(HeightmapType::OceanFloor, minY, height),
           Heightmap(HeightmapType::MotionBlocking, minY, height),
           Heightmap(HeightmapType::MotionBlockingNoLeaves, minY, height)};
  minFirstAvailable_.fill(clampMinFirstAvailable(minY));
  initialized_ = true;
}

void ChunkHeightmaps::assign(std::array<Heightmap, 4> &&maps) {
  maps_ = std::move(maps);
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z)
      refreshMinimum(x, z);
  }
  initialized_ = true;
}

void ChunkHeightmaps::prime(int maxY, const HeightmapBlockGetter &getBlock) {
  for (Heightmap &map : maps_)
    map.reset();
  const int minY = maps_.front().minY();
  minFirstAvailable_.fill(clampMinFirstAvailable(minY));
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      std::array<bool, 4> pending{true, true, true, true};
      for (int y = maxY - 1; y >= minY; --y) {
        const BlockState state = getBlock(x, y, z);
        if (state.is(Blocks::AIR))
          continue;
        const auto stateMatches = finalMapMatches(state);
        for (std::size_t i = 0; i < maps_.size(); ++i) {
          if (pending[i] && stateMatches[i]) {
            maps_[i].setHeight(x, z, y + 1);
            pending[i] = false;
          }
        }
        if (std::none_of(pending.begin(), pending.end(),
                         [](bool value) { return value; }))
          break;
      }
      refreshMinimum(x, z);
    }
  }
}

bool ChunkHeightmaps::update(int localX, int localY, int localZ,
                             const BlockState &state,
                             const HeightmapBlockGetter &getBlock) {
  std::array<bool, 4> rescan{};
  bool changed = applyUpdate(localX, localY, localZ, state, rescan);

  if (std::any_of(rescan.begin(), rescan.end(),
                  [](bool value) { return value; })) {
    const int minY = maps_.front().minY();
    for (int y = localY - 1; y >= minY; --y) {
      const BlockState below = getBlock(localX, y, localZ);
      const auto belowMatches = finalMapMatches(below);
      for (std::size_t i = 0; i < maps_.size(); ++i) {
        if (rescan[i] && belowMatches[i]) {
          maps_[i].setHeight(localX, localZ, y + 1);
          rescan[i] = false;
          changed = true;
        }
      }
      if (std::none_of(rescan.begin(), rescan.end(),
                       [](bool value) { return value; }))
        break;
    }
    for (std::size_t i = 0; i < maps_.size(); ++i) {
      if (rescan[i]) {
        maps_[i].setHeight(localX, localZ, minY);
        changed = true;
      }
    }
  }

  if (changed)
    refreshMinimum(localX, localZ);
  return changed;
}

bool ChunkHeightmaps::updateFromColumn(
    int localX, int localY, int localZ, const BlockState &state,
    const HeightmapColumnScanner &scanColumn) {
  std::array<bool, 4> rescan{};
  bool changed = applyUpdate(localX, localY, localZ, state, rescan);
  if (std::any_of(rescan.begin(), rescan.end(),
                  [](bool value) { return value; })) {
    const auto first = scanColumn(localX, localY - 1, localZ, rescan);
    for (std::size_t i = 0; i < maps_.size(); ++i) {
      if (rescan[i]) {
        maps_[i].setHeight(localX, localZ, first[i]);
        changed = true;
      }
    }
  }
  if (changed)
    refreshMinimum(localX, localZ);
  return changed;
}

bool ChunkHeightmaps::applyUpdate(int localX, int localY, int localZ,
                                  const BlockState &state,
                                  std::array<bool, 4> &rescan) {
  const int column = Heightmap::index(localX, localZ);
  // This filter is the union of the four independent Heightmap.update
  // short-circuits. Most deep piston/redstone writes stop here after one array
  // load instead of probing four packed heights and block predicates.
  const std::int16_t minFirst = minFirstAvailable_[column];
  if (minFirst > std::numeric_limits<std::int16_t>::min() &&
      localY <= static_cast<int>(minFirst) - 2)
    return false;

  // Match LevelChunk.setBlockState's four calls while sharing the new state's
  // predicate evaluation. The maps remain independent; only the downward read
  // for columns in the same write is merged.
  static constexpr std::array<std::size_t, 4> updateOrder{2, 3, 1, 0};
  const auto stateMatches = finalMapMatches(state);
  bool changed = false;
  for (std::size_t mapIndex : updateOrder) {
    Heightmap &map = maps_[mapIndex];
    const int first = map.firstAvailable(localX, localZ);
    if (localY <= first - 2)
      continue;
    if (stateMatches[mapIndex]) {
      if (localY >= first) {
        map.setHeight(localX, localZ, localY + 1);
        changed = true;
      }
    } else if (first - 1 == localY) {
      rescan[mapIndex] = true;
    }
  }

  return changed;
}

void ChunkHeightmaps::refreshMinimum(int localX, int localZ) {
  int minFirst = std::numeric_limits<int>::max();
  for (const Heightmap &map : maps_)
    minFirst = std::min(minFirst, map.firstAvailable(localX, localZ));
  minFirstAvailable_[Heightmap::index(localX, localZ)] =
      clampMinFirstAvailable(minFirst);
}

std::array<bool, 4> ChunkHeightmaps::matchesFinalMaps(
    const BlockState &state) {
  return finalMapMatches(state);
}

} // namespace tuff
