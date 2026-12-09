#include "tuff/world/chunk/chunk_section.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace tuff {
namespace {

unsigned biomeBitsForPaletteSize(std::size_t size) noexcept {
  if (size <= 1)
    return 0;
  return static_cast<unsigned>(std::bit_width(size - 1));
}

} // namespace

// ---------------------------------------------------------------------------
// BiomePaletteContainer（BiomePalettedContainer 的非拥有视图）
// ---------------------------------------------------------------------------
BiomePaletteContainer::BiomePaletteContainer(
    BiomePalettedContainer &storage, BiomeId defaultBiome) noexcept
    : storage_(storage),
      defaultBiome_(defaultBiome == kInvalidBiomeId ? kDefaultBiomeId
                                                    : defaultBiome) {}

BiomePaletteContainer::BiomePaletteContainer(BiomePalettedContainer &storage,
                                             std::string_view defaultBiome)
    : storage_(storage),
      defaultBiome_(defaultBiome.empty() ? kDefaultBiomeId
                                         : internBiomeId(defaultBiome)) {}

BiomeId BiomePaletteContainer::getId(int qx, int qy, int qz) const noexcept {
  return storage_.get(index(qx, qy, qz));
}

std::string_view BiomePaletteContainer::get(int qx, int qy,
                                            int qz) const noexcept {
  return biomeName(getId(qx, qy, qz));
}

void BiomePaletteContainer::set(int qx, int qy, int qz, BiomeId biomeId) {
  if (biomeId == kInvalidBiomeId)
    biomeId = defaultBiome_;
  storage_.set(index(qx, qy, qz), biomeId, /*compactStart=*/true,
               /*resizeMutex=*/nullptr, /*cowIfShared=*/true);
}

void BiomePaletteContainer::set(int qx, int qy, int qz,
                                std::string_view biomeId) {
  set(qx, qy, qz, internBiomeId(biomeId));
}

void BiomePaletteContainer::fill(BiomeId biomeId) {
  if (biomeId == kInvalidBiomeId)
    biomeId = kDefaultBiomeId;
  storage_.fill(biomeId);
}

void BiomePaletteContainer::fill(std::string_view biomeId) {
  fill(biomeId.empty() ? kDefaultBiomeId : internBiomeId(biomeId));
}

bool BiomePaletteContainer::isUniform() const noexcept {
  if (storage_.isSingle())
    return true;
  const BiomeId first = storage_.get(0);
  for (std::size_t i = 1; i < kCellCount; ++i) {
    if (storage_.get(i) != first)
      return false;
  }
  return true;
}

void BiomePaletteContainer::pack(std::vector<std::string> &outPalette,
                                 std::vector<std::uint64_t> &outData,
                                 int &outBits) const {
  packStorage(storage_, outPalette, outData, outBits);
}

void BiomePaletteContainer::packStorage(const BiomePalettedContainer &storage,
                                        std::vector<std::string> &outPalette,
                                        std::vector<std::uint64_t> &outData,
                                        int &outBits) {
  outPalette.clear();
  outData.clear();
  if (storage.isSingle()) {
    outPalette.emplace_back(biomeName(storage.singleValue()));
    outBits = 0;
    return;
  }

  std::array<BiomeId, kCellCount> uniqueIds{};
  std::size_t uniqueCount = 0;
  std::array<std::uint8_t, kCellCount> remappedCells{};
  for (std::size_t i = 0; i < kCellCount; ++i) {
    const BiomeId bid = storage.get(i);
    std::size_t found = uniqueCount;
    for (std::size_t p = 0; p < uniqueCount; ++p) {
      if (uniqueIds[p] == bid) {
        found = p;
        break;
      }
    }
    if (found == uniqueCount) {
      uniqueIds[uniqueCount++] = bid;
      outPalette.emplace_back(biomeName(bid));
    }
    remappedCells[i] = static_cast<std::uint8_t>(found);
  }

  const unsigned bits = biomeBitsForPaletteSize(outPalette.size());
  outBits = static_cast<int>(bits);
  if (bits == 0)
    return;

  bit_packer::packFrom(
      kCellCount, static_cast<int>(bits),
      [&](std::size_t i) -> std::uint64_t { return remappedCells[i]; },
      outData);
}

bool BiomePaletteContainer::unpack(std::span<const std::string> palette,
                                   std::span<const std::uint64_t> data,
                                   std::string &error) {
  if (palette.empty() || palette.size() > kCellCount) {
    error = "biomes palette size must be in 1..64";
    return false;
  }
  const unsigned bits = biomeBitsForPaletteSize(palette.size());
  if (bits == 0) {
    if (!data.empty()) {
      error = "single biome palette has unexpected data";
      return false;
    }
    fill(palette.front());
    return true;
  }
  const std::size_t expectedLongs =
      bit_packer::wordCountFor(kCellCount, static_cast<int>(bits));
  if (data.size() != expectedLongs) {
    error = "biomes palette data length is invalid";
    return false;
  }
  std::array<BiomeId, kCellCount> palIds{};
  for (std::size_t p = 0; p < palette.size(); ++p)
    palIds[p] = internBiomeId(palette[p]);
  std::array<BiomeId, kCellCount> cells{};
  for (std::size_t i = 0; i < kCellCount; ++i) {
    const std::size_t val = static_cast<std::size_t>(
        bit_packer::unpackAt(data, i, static_cast<int>(bits)));
    if (val >= palette.size()) {
      error = "biomes palette index is out of range";
      return false;
    }
    cells[i] = palIds[val];
  }
  storage_ = BiomePalettedContainer::fromValues(cells);
  return true;
}

// ---------------------------------------------------------------------------
// Section
// ---------------------------------------------------------------------------
bool BlockSection::hasTickingInBucket32(int bucketBase) const {
  const SectionStorage *base = blocks.storage();
  if (!base)
    return stateIsRandomlyTickingId(blocks.singleValue());
  const std::size_t start = static_cast<std::size_t>(bucketBase);
  const std::size_t end = start + 32u;
  if (base->isDirect()) {
    for (std::size_t i = start; i < end; ++i) {
      if (stateIsRandomlyTickingId(base->valueAt(i)))
        return true;
    }
    return false;
  }
  for (std::size_t i = start; i < end; ++i) {
    if (base->extra.isTickingIndex(base->indexAt(i)))
      return true;
  }
  return false;
}

void BlockSection::onRandomTickCellChanged(int index, bool becameTicking) {
  const std::size_t mini =
      static_cast<std::size_t>(index) / kRandomTickMinisectionSize;
  const std::uint16_t prevCount = tickingBlockCount;
  if (becameTicking) {
    const std::uint16_t nextCount = static_cast<std::uint16_t>(prevCount + 1);
    tickingBlockCount = nextCount;
    ++randomTickByMinisection.counts[mini];
    if (!randomTickByMinisection.filterValid) {
      if (prevCount == 0) {
        randomTickFilter.exactCells[0] = static_cast<std::uint16_t>(index);
        randomTickByMinisection.filterValid = true;
      }
      return;
    }
    if (nextCount <= kRandomTickExactLimit) {
      randomTickFilter.exactCells[prevCount] =
          static_cast<std::uint16_t>(index);
    } else if (prevCount == kRandomTickExactLimit) {
      const auto prev = randomTickFilter.exactCells;
      std::array<std::uint64_t, 2> bits{0, 0};
      for (const std::uint16_t c : prev) {
        const unsigned b = static_cast<unsigned>(c) >> 5u;
        bits[b >> 6u] |= std::uint64_t{1} << (b & 63u);
      }
      const unsigned b = static_cast<unsigned>(index) >> 5u;
      bits[b >> 6u] |= std::uint64_t{1} << (b & 63u);
      randomTickFilter.occupancyBits = bits;
    } else {
      const unsigned b = static_cast<unsigned>(index) >> 5u;
      randomTickFilter.occupancyBits[b >> 6u] |= std::uint64_t{1} << (b & 63u);
    }
  } else {
    const std::uint16_t nextCount = static_cast<std::uint16_t>(prevCount - 1);
    tickingBlockCount = nextCount;
    --randomTickByMinisection.counts[mini];
    if (!randomTickByMinisection.filterValid) {
      if (nextCount == 0) {
        randomTickFilter.occupancyBits = {0, 0};
        randomTickByMinisection.filterValid = true;
      }
      return;
    }
    if (nextCount == 0) {
      randomTickFilter.occupancyBits = {0, 0};
    } else if (prevCount <= kRandomTickExactLimit) {
      const auto target = static_cast<std::uint16_t>(index);
      for (std::uint16_t i = 0; i < prevCount; ++i) {
        if (randomTickFilter.exactCells[i] == target) {
          randomTickFilter.exactCells[i] =
              randomTickFilter.exactCells[nextCount];
          break;
        }
      }
    } else if (nextCount == kRandomTickExactLimit) {
      randomTickByMinisection.filterValid = false;
    } else {
      const int bucketBase = index & ~31;
      if (!hasTickingInBucket32(bucketBase)) {
        const unsigned b = static_cast<unsigned>(index) >> 5u;
        randomTickFilter.occupancyBits[b >> 6u] &=
            ~(std::uint64_t{1} << (b & 63u));
      }
    }
  }
}

void BlockSection::updateCounters(int index, BlockState::Id previous,
                                  BlockState::Id state) {
  const std::uint8_t prevF = blockStateFastFlags(previous);
  const std::uint8_t nextF = blockStateFastFlags(state);
  const std::uint8_t diff = static_cast<std::uint8_t>(
      (prevF ^ nextF) & detail::kStateFlagSectionCounterMask);
  if (diff == 0)
    return;
  if (diff & detail::kStateFlagNonAir) {
    const std::uint16_t nextNonEmpty =
        (nextF & detail::kStateFlagNonAir)
            ? static_cast<std::uint16_t>(nonEmpty + 1)
            : static_cast<std::uint16_t>(nonEmpty - 1);
    std::atomic_ref<std::uint16_t>(nonEmpty).store(nextNonEmpty,
                                                   std::memory_order_relaxed);
  }
  if (diff & detail::kStateFlagRandomTick) {
    onRandomTickCellChanged(index, (nextF & detail::kStateFlagRandomTick) != 0);
  }
  if (diff & detail::kStateFlagHasFluid) {
    if (nextF & detail::kStateFlagHasFluid)
      ++fluidCount;
    else
      --fluidCount;
  }
}

void BlockSection::rebuildRandomTickFilter() {
  const std::uint16_t count = tickingBlockCount;
  if (count == 0) {
    randomTickFilter.occupancyBits = {0, 0};
    randomTickByMinisection.filterValid = true;
    return;
  }
  const SectionStorage *base = blocks.storage();
  if (!base) {
    if (stateIsRandomlyTickingId(blocks.singleValue())) {
      randomTickFilter.occupancyBits = {~std::uint64_t{0}, ~std::uint64_t{0}};
    } else {
      randomTickFilter.occupancyBits = {0, 0};
    }
    randomTickByMinisection.filterValid = true;
    return;
  }
  if (count <= kRandomTickExactLimit) {
    std::array<std::uint16_t, kRandomTickExactLimit> exact{};
    std::uint16_t found = 0;
    visitSectionStorage(base, [&](const auto *typed) {
      using BlockT = std::remove_pointer_t<decltype(typed)>;
      if constexpr (BlockT::kIsDirect) {
        for (std::size_t i = 0; i < kLightVolume; ++i) {
          if (stateIsRandomlyTickingId(typed->valueAt(i))) {
            exact[found++] = static_cast<std::uint16_t>(i);
            if (found == count)
              return;
          }
        }
      } else {
        for (std::size_t i = 0; i < kLightVolume; ++i) {
          if (typed->extra.isTickingIndex(typed->indexAt(i))) {
            exact[found++] = static_cast<std::uint16_t>(i);
            if (found == count)
              return;
          }
        }
      }
    });
    randomTickFilter.exactCells = exact;
    randomTickByMinisection.filterValid = true;
    return;
  }
  std::array<std::uint64_t, 2> bits{0, 0};
  visitSectionStorage(base, [&](const auto *typed) {
    using BlockT = std::remove_pointer_t<decltype(typed)>;
    if constexpr (BlockT::kIsDirect) {
      for (std::size_t bucket = 0; bucket < 128u; ++bucket) {
        const std::size_t start = bucket << 5u;
        for (std::size_t i = start; i < start + 32u; ++i) {
          if (stateIsRandomlyTickingId(typed->valueAt(i))) {
            bits[bucket >> 6u] |= std::uint64_t{1} << (bucket & 63u);
            break;
          }
        }
      }
    } else {
      for (std::size_t bucket = 0; bucket < 128u; ++bucket) {
        const std::size_t start = bucket << 5u;
        for (std::size_t i = start; i < start + 32u; ++i) {
          if (typed->extra.isTickingIndex(typed->indexAt(i))) {
            bits[bucket >> 6u] |= std::uint64_t{1} << (bucket & 63u);
            break;
          }
        }
      }
    }
  });
  randomTickFilter.occupancyBits = bits;
  randomTickByMinisection.filterValid = true;
}

BlockSection BlockSection::share() const {
  BlockSection out;
  out.nonEmpty = nonEmpty;
  out.tickingBlockCount = tickingBlockCount;
  out.fluidCount = fluidCount;
  out.setSectionY(sectionY_);
  out.randomTickByMinisection = randomTickByMinisection;
  out.randomTickFilter = randomTickFilter;
  out.lastPaletteState = lastPaletteState;
  out.lastPaletteIndex = lastPaletteIndex;
  out.lastPaletteValid = lastPaletteValid;
  out.blocks = blocks;
  return out;
}

void BlockSection::initSingleRandomTick(BlockState::Id state) {
  const bool ticking = stateIsRandomlyTickingId(state);
  tickingBlockCount = ticking ? static_cast<std::uint16_t>(kLightVolume) : 0;
  fluidCount =
      blockStateHasFluid(state) ? static_cast<std::uint16_t>(kLightVolume) : 0;
  if (ticking) {
    randomTickByMinisection.counts.fill(
        static_cast<std::uint8_t>(kRandomTickMinisectionSize));
    randomTickByMinisection.counts.back() =
        static_cast<std::uint8_t>(kRandomTickLastMinisectionSize);
    randomTickFilter.occupancyBits = {~std::uint64_t{0}, ~std::uint64_t{0}};
  } else {
    randomTickByMinisection.counts.fill(0);
    randomTickFilter.occupancyBits = {0, 0};
  }
  randomTickByMinisection.filterValid = true;
}

BlockState::Id BlockSection::set(int index, BlockState::Id state, bool compact,
                                 std::shared_mutex *resizeMutex) {
  const auto cell = static_cast<std::size_t>(index);
  SectionStorage *base = blocks.storageMut();
  if (!resizeMutex && base && base->bits == 8) [[likely]] {
    auto *s8 = static_cast<SectionStorage8 *>(base);
    std::uint16_t targetIdx = 0;
    bool haveTarget = false;
    if (lastPaletteValid && lastPaletteState == state &&
        lastPaletteIndex < s8->paletteSize &&
        s8->palette[lastPaletteIndex] == state) [[likely]] {
      targetIdx = lastPaletteIndex;
      haveTarget = true;
    } else {
      const std::uint16_t pSize = s8->paletteSize;
      std::uint16_t found = pSize;
      for (std::uint16_t i = 0; i < pSize; ++i) {
        if (s8->palette[i] == state) {
          found = i;
          break;
        }
      }
      if (found < pSize) {
        targetIdx = found;
        haveTarget = true;
      } else if (pSize < 256) {
        targetIdx = pSize;
        s8->palette[targetIdx] = state;
        s8->extra.setTickingIndex(targetIdx, stateIsRandomlyTickingId(state));
        s8->paletteSize = static_cast<std::uint16_t>(pSize + 1);
        haveTarget = true;
      }
      if (haveTarget) {
        lastPaletteState = state;
        lastPaletteIndex = targetIdx;
        lastPaletteValid = true;
      }
    }
    if (haveTarget) [[likely]] {
      std::uint16_t prevIdx;
      if constexpr (std::endian::native == std::endian::little) {
        auto *bytes = reinterpret_cast<std::uint8_t *>(s8->words.data());
        prevIdx = bytes[cell];
        if (prevIdx == targetIdx)
          return state;
        const BlockState::Id previous = s8->palette[prevIdx];
        if (previous == state)
          return previous;
        bytes[cell] = static_cast<std::uint8_t>(targetIdx);
        const std::uint8_t prevF = blockStateFastFlags(previous);
        const std::uint8_t nextF = blockStateFastFlags(state);
        const std::uint8_t diff = static_cast<std::uint8_t>(
            (prevF ^ nextF) & detail::kStateFlagSectionCounterMask);
        if (diff != 0) {
          if (diff & detail::kStateFlagNonAir) {
            const std::uint16_t nextNonEmpty =
                (nextF & detail::kStateFlagNonAir)
                    ? static_cast<std::uint16_t>(nonEmpty + 1)
                    : static_cast<std::uint16_t>(nonEmpty - 1);
            std::atomic_ref<std::uint16_t>(nonEmpty).store(
                nextNonEmpty, std::memory_order_relaxed);
          }
          if (diff & detail::kStateFlagRandomTick) {
            onRandomTickCellChanged(
                index, (nextF & detail::kStateFlagRandomTick) != 0);
          }
          if (diff & detail::kStateFlagHasFluid) {
            if (nextF & detail::kStateFlagHasFluid)
              ++fluidCount;
            else
              --fluidCount;
          }
        }
        return previous;
      } else {
        prevIdx = s8->indexAt(cell);
        if (prevIdx == targetIdx)
          return state;
        const BlockState::Id previous = s8->palette[prevIdx];
        if (previous == state)
          return previous;
        s8->setIndexAt(cell, targetIdx);
        updateCounters(index, previous, state);
        return previous;
      }
    }
  }
  const BlockState::Id previous =
      blocks.set(cell, state, compact, resizeMutex, /*cowIfShared=*/false);
  if (previous == state)
    return previous;
  lastPaletteValid = false;
  updateCounters(index, previous, state);
  return previous;
}

BiomePaletteContainer BaseChunk::biomes(int sectionIndex,
                                       std::string_view defaultBiome) {
  const int index =
      sectionIndex >= 0 && sectionIndex < sectionCount() ? sectionIndex : 0;
  const BiomeId defId =
      defaultBiome.empty() ? defaultBiome_ : internBiomeId(defaultBiome);
  return BiomePaletteContainer(
      biomeSections[static_cast<std::size_t>(index)], defId);
}

BiomeId BaseChunk::getNoiseBiomeId(int quartX, int quartY,
                                   int quartZ) const noexcept {
  const int minQuartY = minY_ >> 2;
  const int maxQuartY = (maxY() >> 2) - 1;
  const int clampedY = std::clamp(quartY, minQuartY, maxQuartY);
  const int secIdx = (clampedY >> 2) - minSectionY();
  if (secIdx < 0 || secIdx >= sectionCount())
    return defaultBiome_;
  return biomeSections[static_cast<std::size_t>(secIdx)].get(
      BiomePaletteContainer::index(quartX & 3, clampedY & 3, quartZ & 3));
}

std::string_view BaseChunk::getNoiseBiome(int quartX, int quartY,
                                          int quartZ) const {
  return biomeName(getNoiseBiomeId(quartX, quartY, quartZ));
}

BlockState BaseChunk::voidAirStateSlow() noexcept {
  return defaultState("void_air");
}

FluidState BaseChunk::getFluidState(int x, int y, int z) const {
  if (isOutsideBuildHeight(y))
    return FluidState{};
  const BlockSection &sec =
      sections[static_cast<std::size_t>(sectionIndex(y))];
  if (sec.hasOnlyAir())
    return FluidState{};
  return sec.getFluidState(x & 15, y & 15, z & 15);
}

} // namespace tuff
