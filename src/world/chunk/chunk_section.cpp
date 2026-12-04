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

std::uint8_t nextSectionBitsForWidth(std::uint8_t bits) noexcept {
  if (bits < 2)
    return 2;
  if (bits < 4)
    return 4;
  if (bits < 8)
    return 8;
  return 16;
}

void updateSectionCounters(
    std::uint16_t &nonEmpty, std::uint16_t &tickingBlockCount,
    std::uint16_t &fluidCount,
    std::array<std::uint8_t, kRandomTickMinisectionCount> &minisections,
    int index, BlockState::Id previous, BlockState::Id state) {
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
    const std::size_t mini =
        static_cast<std::size_t>(index) / kRandomTickMinisectionSize;
    if (nextF & detail::kStateFlagRandomTick) {
      ++tickingBlockCount;
      ++minisections[mini];
    } else {
      --tickingBlockCount;
      --minisections[mini];
    }
  }
  if (diff & detail::kStateFlagHasFluid) {
    if (nextF & detail::kStateFlagHasFluid)
      ++fluidCount;
    else
      --fluidCount;
  }
}

} // namespace

std::shared_ptr<SectionStorage>
makeSectionStorageForBits(std::uint8_t bits) {
  if (bits <= 1)
    return std::make_shared<SectionStoragePacked<1>>();
  if (bits <= 2)
    return std::make_shared<SectionStoragePacked<2>>();
  if (bits <= 4)
    return std::make_shared<SectionStoragePacked<4>>();
  if (bits <= 8)
    return std::make_shared<SectionStorage8>();
  if (bits <= 16)
    return std::make_shared<SectionStorage16>();
  return nullptr;
}

// ---------------------------------------------------------------------------
// BiomePaletteContainer（Section::biomeData 的非拥有视图）
// ---------------------------------------------------------------------------
BiomePaletteContainer::BiomePaletteContainer(
    std::shared_ptr<SectionBiomes> &storage, std::string defaultBiome)
    : storage_(storage),
      defaultBiome_(defaultBiome.empty() ? std::string("minecraft:plains")
                                         : std::move(defaultBiome)) {}

SectionBiomes &BiomePaletteContainer::ensure() {
  if (!storage_) {
    storage_ = std::make_shared<SectionBiomes>();
    storage_->palette.push_back(defaultBiome_);
    storage_->indices.fill(0);
  }
  return *storage_;
}

const SectionBiomes *BiomePaletteContainer::peek() const {
  return storage_.get();
}

std::uint8_t BiomePaletteContainer::intern(std::string_view biomeId) {
  SectionBiomes &data = ensure();
  for (std::size_t i = 0; i < data.palette.size(); ++i) {
    if (data.palette[i] == biomeId)
      return static_cast<std::uint8_t>(i);
  }
  if (data.palette.size() >= kCellCount) {
    // 4x4x4 容器最多 64 个不同值；先按仍被引用的项压缩，再尝试复用。
    std::array<bool, kCellCount> used{};
    for (std::uint8_t idx : data.indices) {
      if (idx < data.palette.size())
        used[idx] = true;
    }
    std::array<std::uint8_t, kCellCount> remap{};
    std::vector<std::string> compacted;
    compacted.reserve(data.palette.size());
    for (std::size_t i = 0; i < data.palette.size(); ++i) {
      if (used[i]) {
        remap[i] = static_cast<std::uint8_t>(compacted.size());
        compacted.push_back(std::move(data.palette[i]));
      }
    }
    for (std::uint8_t &idx : data.indices)
      idx = remap[idx];
    data.palette = std::move(compacted);
    for (std::size_t i = 0; i < data.palette.size(); ++i) {
      if (data.palette[i] == biomeId)
        return static_cast<std::uint8_t>(i);
    }
  }
  const std::uint8_t id = static_cast<std::uint8_t>(data.palette.size());
  data.palette.emplace_back(biomeId);
  return id;
}

const std::string &BiomePaletteContainer::get(int qx, int qy, int qz) const {
  const SectionBiomes *data = peek();
  if (!data || data->palette.empty())
    return defaultBiome_;
  const std::uint8_t pIdx = data->indices[index(qx, qy, qz)];
  return data->palette[pIdx < data->palette.size() ? pIdx : 0];
}

void BiomePaletteContainer::set(int qx, int qy, int qz,
                                std::string_view biomeId) {
  SectionBiomes &data = ensure();
  const std::size_t cell = index(qx, qy, qz);
  const std::uint8_t prev = data.indices[cell];
  if (prev < data.palette.size() && data.palette[prev] == biomeId)
    return;
  data.indices[cell] = intern(biomeId);
}

void BiomePaletteContainer::fill(std::string_view biomeId) {
  storage_ = std::make_shared<SectionBiomes>();
  storage_->palette.emplace_back(
      biomeId.empty() ? std::string_view{"minecraft:plains"} : biomeId);
  storage_->indices.fill(0);
}

bool BiomePaletteContainer::isUniform() const {
  const SectionBiomes *data = peek();
  return !data || data->palette.size() <= 1;
}

const std::vector<std::string> &BiomePaletteContainer::palette() {
  return ensure().palette;
}

const std::array<std::uint8_t, BiomePaletteContainer::kCellCount> &
BiomePaletteContainer::indices() {
  return ensure().indices;
}

void BiomePaletteContainer::pack(std::vector<std::string> &outPalette,
                                 std::vector<std::uint64_t> &outData,
                                 int &outBits) const {
  outPalette.clear();
  outData.clear();
  const SectionBiomes *data = peek();
  if (!data || data->palette.empty()) {
    outPalette.push_back(defaultBiome_);
    outBits = 0;
    return;
  }

  std::array<std::int16_t, 256> remap{};
  remap.fill(-1);
  std::array<std::uint8_t, kCellCount> remappedCells{};
  for (std::size_t i = 0; i < kCellCount; ++i) {
    const std::uint8_t raw = data->indices[i];
    if (remap[raw] < 0) {
      remap[raw] = static_cast<std::int16_t>(outPalette.size());
      outPalette.push_back(
          raw < data->palette.size() ? data->palette[raw] : defaultBiome_);
    }
    remappedCells[i] = static_cast<std::uint8_t>(remap[raw]);
  }

  const unsigned bits = biomeBitsForPaletteSize(outPalette.size());
  outBits = static_cast<int>(bits);
  if (bits == 0)
    return;

  const std::size_t perLong = 64u / bits;
  const std::size_t longCount = (kCellCount + perLong - 1u) / perLong;
  outData.assign(longCount, 0ull);
  for (std::size_t i = 0; i < kCellCount; ++i) {
    const std::size_t wordIdx = i / perLong;
    const std::size_t bitOffset = (i % perLong) * bits;
    outData[wordIdx] |=
        static_cast<std::uint64_t>(remappedCells[i]) << bitOffset;
  }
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
    ensure().palette.assign(palette.begin(), palette.end());
    storage_->indices.fill(0);
    return true;
  }
  const std::size_t perLong = 64u / bits;
  const std::size_t expectedLongs = (kCellCount + perLong - 1u) / perLong;
  if (data.size() != expectedLongs) {
    error = "biomes palette data length is invalid";
    return false;
  }
  const std::uint64_t mask = (std::uint64_t{1} << bits) - 1ull;
  std::array<std::uint8_t, kCellCount> parsed{};
  for (std::size_t i = 0; i < kCellCount; ++i) {
    const std::size_t wordIdx = i / perLong;
    const std::size_t bitOffset = (i % perLong) * bits;
    const std::size_t val =
        static_cast<std::size_t>((data[wordIdx] >> bitOffset) & mask);
    if (val >= palette.size()) {
      error = "biomes palette index is out of range";
      return false;
    }
    parsed[i] = static_cast<std::uint8_t>(val);
  }
  ensure().palette.assign(palette.begin(), palette.end());
  storage_->indices = parsed;
  return true;
}

// ---------------------------------------------------------------------------
// Section
// ---------------------------------------------------------------------------
bool BlockSection::tryGetRandomlyTicking(int index, BlockState::Id &outId) const {
  const SectionStorage *base = storage.get();
  if (!base) {
    if (!stateIsRandomlyTickingId(single))
      return false;
    outId = single;
    return true;
  }
  const std::uint16_t idx = base->indexAt(static_cast<std::size_t>(index));
  if (!base->paletteTickingPtr[idx])
    return false;
  outId = base->palettePtr[idx];
  return true;
}

BlockSection BlockSection::share() const {
  BlockSection out;
  out.nonEmpty = nonEmpty;
  out.tickingBlockCount = tickingBlockCount;
  out.fluidCount = fluidCount;
  out.single = single;
  out.setSectionY(sectionY_);
  out.randomTickByMinisection = randomTickByMinisection;
  out.lastPaletteState = lastPaletteState;
  out.lastPaletteIndex = lastPaletteIndex;
  out.lastPaletteValid = lastPaletteValid;
  out.storage = storage;
  return out;
}

void BlockSection::initSingleRandomTick(BlockState::Id state) {
  const bool ticking = stateIsRandomlyTickingId(state);
  tickingBlockCount = ticking ? static_cast<std::uint16_t>(kLightVolume) : 0;
  fluidCount =
      blockStateHasFluid(state) ? static_cast<std::uint16_t>(kLightVolume) : 0;
  if (ticking) {
    randomTickByMinisection.fill(
        static_cast<std::uint8_t>(kRandomTickMinisectionSize));
    randomTickByMinisection.back() =
        static_cast<std::uint8_t>(kRandomTickLastMinisectionSize);
  } else {
    randomTickByMinisection.fill(0);
  }
}

BlockState::Id BlockSection::set(int index, BlockState::Id state, bool compact,
                            std::shared_mutex *resizeMutex) {
  const auto cell = static_cast<std::size_t>(index);
  SectionStorage *base = storage.get();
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
        s8->paletteTicking[targetIdx] =
            (blockStateFastFlags(state) & detail::kStateFlagRandomTick) ? 1 : 0;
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
            const std::size_t mini = cell / kRandomTickMinisectionSize;
            if (nextF & detail::kStateFlagRandomTick) {
              ++tickingBlockCount;
              ++randomTickByMinisection[mini];
            } else {
              --tickingBlockCount;
              --randomTickByMinisection[mini];
            }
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
        updateSectionCounters(nonEmpty, tickingBlockCount, fluidCount,
                              randomTickByMinisection, index, previous, state);
        return previous;
      }
    }
  }
  const auto previous = get(index);
  if (previous == state)
    return previous;
  if (!base) {
    auto next = makeSectionStorageForBits(compact ? 1 : 8);
    visitSectionStorage(next.get(), [&](auto *block) {
      block->palette[0] = single;
      block->paletteTicking[0] = stateIsRandomlyTickingId(single) ? 1 : 0;
      block->palette[1] = state;
      block->paletteTicking[1] = stateIsRandomlyTickingId(state) ? 1 : 0;
      block->paletteSize = 2;
      block->setIndexAt(cell, 1);
    });
    lastPaletteState = state;
    lastPaletteIndex = 1;
    lastPaletteValid = true;
    if (resizeMutex) {
      std::unique_lock lock(*resizeMutex);
      storage = std::move(next);
    } else {
      storage = std::move(next);
    }
  } else {
    visitSectionStorage(base, [&](auto *block) {
      using BlockT = std::remove_pointer_t<decltype(block)>;
      if (lastPaletteValid && lastPaletteState == state &&
          lastPaletteIndex < block->paletteSize &&
          block->palette[lastPaletteIndex] == state) {
        if (resizeMutex)
          block->atomicSetIndexAt(cell, lastPaletteIndex);
        else
          block->setIndexAt(cell, lastPaletteIndex);
        return;
      }
      const auto end = block->palette.begin() + block->paletteSize;
      auto found = std::find(block->palette.begin(), end, state);
      std::uint16_t targetIdx = 0;
      if (found == end) {
        if (block->paletteSize < BlockT::kPaletteCapacity) {
          targetIdx = block->paletteSize;
          std::atomic_ref<BlockState::Id>(block->palette[targetIdx])
              .store(state, std::memory_order_release);
          block->paletteTicking[targetIdx] =
              stateIsRandomlyTickingId(state) ? 1 : 0;
          std::atomic_ref<std::uint16_t>(block->paletteSize)
              .store(static_cast<std::uint16_t>(targetIdx + 1),
                     std::memory_order_release);
        } else {
          if constexpr (std::is_same_v<BlockT, SectionStorage16>) {
            throw std::logic_error("section palette overflow");
          } else {
            auto nextStorage =
                makeSectionStorageForBits(nextSectionBitsForWidth(block->bits));
            visitSectionStorage(nextStorage.get(), [&](auto *wider) {
              std::copy(block->palette.begin(), end, wider->palette.begin());
              std::copy(block->paletteTicking.begin(),
                        block->paletteTicking.begin() + block->paletteSize,
                        wider->paletteTicking.begin());
              wider->palette[block->paletteSize] = state;
              wider->paletteTicking[block->paletteSize] =
                  stateIsRandomlyTickingId(state) ? 1 : 0;
              wider->paletteSize =
                  static_cast<std::uint16_t>(block->paletteSize + 1);
              for (std::size_t i = 0; i < kLightVolume; ++i)
                wider->setIndexAt(i, block->indexAt(i));
              wider->setIndexAt(cell, block->paletteSize);
            });
            if (resizeMutex) {
              std::unique_lock lock(*resizeMutex);
              storage = std::move(nextStorage);
            } else {
              storage = std::move(nextStorage);
            }
            return;
          }
        }
      } else {
        targetIdx = static_cast<std::uint16_t>(found - block->palette.begin());
      }
      lastPaletteState = state;
      lastPaletteIndex = targetIdx;
      lastPaletteValid = true;
      if (resizeMutex)
        block->atomicSetIndexAt(cell, targetIdx);
      else
        block->setIndexAt(cell, targetIdx);
    });
  }
  updateSectionCounters(nonEmpty, tickingBlockCount, fluidCount,
                        randomTickByMinisection, index, previous, state);
  return previous;
}

BiomePaletteContainer BaseChunk::biomes(int sectionIndex,
                                       std::string_view defaultBiome) {
  const int index =
      sectionIndex >= 0 && sectionIndex < sectionCount() ? sectionIndex : 0;
  return BiomePaletteContainer(
      biomeSections[static_cast<std::size_t>(index)],
      defaultBiome.empty() ? defaultBiome_ : std::string(defaultBiome));
}

std::string_view BaseChunk::getNoiseBiome(int quartX, int quartY,
                                          int quartZ) const {
  const int minQuartY = minY_ >> 2;
  const int maxQuartY = (maxY() >> 2) - 1;
  const int clampedY = std::clamp(quartY, minQuartY, maxQuartY);
  const int secIdx = (clampedY >> 2) - minSectionY();
  if (secIdx < 0 || secIdx >= sectionCount())
    return defaultBiome_;
  const auto &storage = biomeSections[static_cast<std::size_t>(secIdx)];
  if (!storage || storage->palette.empty())
    return defaultBiome_;
  const std::uint8_t pIdx =
      storage->indices[BiomePaletteContainer::index(quartX & 3, clampedY & 3,
                                                    quartZ & 3)];
  return storage->palette[pIdx < storage->palette.size() ? pIdx : 0];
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
