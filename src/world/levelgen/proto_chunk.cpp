#include "tuff/world/levelgen/proto_chunk.hpp"

#include "tuff/core/flat_hash_map.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/levelgen/density_function.hpp"
#include "tuff/world/levelgen/structure.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <unordered_map>

namespace tuff::worldgen {

CarvingMask::CarvingMask(int minY, int height)
    : minY_(static_cast<std::int16_t>(minY)),
      height_(static_cast<std::uint16_t>(height > 0 ? height : 0)),
      wordCount_(static_cast<std::uint16_t>(
          height > 0 ? ((static_cast<std::size_t>(256) *
                             static_cast<std::size_t>(height) +
                         63u) >>
                        6u)
                     : 0u)) {
  if (height <= 0 || height > kMaxWorldHeight)
    throw std::invalid_argument(
        "CarvingMask height must be in 1..kMaxWorldHeight");
}

CarvingMask::CarvingMask(const CarvingMask &other)
    : minY_(other.minY_), height_(other.height_), wordCount_(other.wordCount_) {
  if (other.words_ && wordCount_ > 0) {
    words_ = std::make_unique<std::uint64_t[]>(wordCount_);
    std::copy_n(other.words_.get(), wordCount_, words_.get());
  }
}

CarvingMask &CarvingMask::operator=(const CarvingMask &other) {
  if (this != &other) {
    minY_ = other.minY_;
    height_ = other.height_;
    wordCount_ = other.wordCount_;
    if (other.words_ && wordCount_ > 0) {
      words_ = std::make_unique<std::uint64_t[]>(wordCount_);
      std::copy_n(other.words_.get(), wordCount_, words_.get());
    } else {
      words_.reset();
    }
  }
  return *this;
}

std::size_t CarvingMask::bitIndex(int localX, int y, int localZ) const {
  if (y < minY_ || y >= static_cast<int>(minY_) + static_cast<int>(height_))
    throw std::out_of_range("CarvingMask y coordinate out of range");
  return static_cast<std::size_t>((localX & 15) | ((localZ & 15) << 4) |
                                  ((y - minY_) << 8));
}

bool CarvingMask::get(int localX, int y, int localZ) const {
  if (!words_ || y < minY_ ||
      y >= static_cast<int>(minY_) + static_cast<int>(height_))
    return false;
  const std::size_t idx = bitIndex(localX, y, localZ);
  const std::size_t wordIdx = idx >> 6u;
  if (wordIdx >= wordCount_)
    return false;
  return ((words_[wordIdx] >> (idx & 63u)) & 1ull) != 0ull;
}

void CarvingMask::set(int localX, int y, int localZ) {
  const std::size_t idx = bitIndex(localX, y, localZ);
  const std::size_t wordIdx = idx >> 6u;
  if (!words_) {
    words_ = std::make_unique<std::uint64_t[]>(wordCount_);
    std::fill_n(words_.get(), wordCount_, std::uint64_t{0});
  }
  words_[wordIdx] |= (std::uint64_t{1} << (idx & 63u));
}

std::vector<std::uint64_t> CarvingMask::toLongArray() const {
  if (!words_)
    return {};
  std::size_t end = wordCount_;
  while (end > 0 && words_[end - 1] == 0ull)
    --end;
  return std::vector<std::uint64_t>(words_.get(), words_.get() + end);
}

CarvingMask CarvingMask::fromLongArray(std::span<const std::uint64_t> data,
                                       int minY, int height) {
  CarvingMask mask(minY, height);
  if (data.empty())
    return mask;
  mask.words_ = std::make_unique<std::uint64_t[]>(mask.wordCount_);
  std::fill_n(mask.words_.get(), mask.wordCount_, std::uint64_t{0});
  const std::size_t copyCount =
      std::min<std::size_t>(mask.wordCount_, data.size());
  for (std::size_t i = 0; i < copyCount; ++i)
    mask.words_[i] = data[i];
  return mask;
}

ProtoChunk::ProtoChunk(ChunkTicketPos pos, int minY, int height,
                       std::string_view defaultBiome)
    : BaseChunk(ChunkKind::Proto) {
  if ((minY & 15) != 0 || height <= 0 || (height & 15) != 0 ||
      height > kMaxWorldHeight) {
    throw std::invalid_argument(
        "ProtoChunk minY and height must be multiples of 16 within kMaxWorldHeight");
  }
  initialize(pos, minY, height);
  if (!defaultBiome.empty() && defaultBiome != "minecraft:plains") {
    setDefaultBiome(defaultBiome);
    if (defaultBiomeId() != kDefaultBiomeId) {
      for (int i = 0; i < sectionCount(); ++i)
        biomeSections[static_cast<std::size_t>(i)].fill(defaultBiomeId());
    }
  }
}

void ProtoChunk::setPersistedStatus(ChunkStatusId status) {
  status_.value.store(status, std::memory_order_release);
  // 对齐 Java 26.1 `ProtoChunk.setPersistedStatus` (lines 230-237)：
  // 当区块推进到（或超过）`belowZeroRetrogen.targetStatus()` 时清除升级状态。
  if (belowZeroRetrogen_.has_value() &&
      static_cast<int>(status) >=
          static_cast<int>(belowZeroRetrogen_->targetStatus)) {
    belowZeroRetrogen_.reset();
  }
}

FluidState ProtoChunk::getFluidState(int x, int y, int z) const {
  if (isOutsideBuildHeight(y))
    return FluidState{};
  const ProtoChunkSection &sec =
      BaseChunk::sections[static_cast<std::size_t>(sectionIndex(y))];
  if (sec.hasOnlyAir())
    return FluidState{};
  return sec.getFluidState(x & 15, y & 15, z & 15);
}

std::optional<BlockState> ProtoChunk::setBlockState(int x, int y, int z,
                                                    const BlockState &state,
                                                    int flags) {
  (void)flags;
  if (isOutsideBuildHeight(y))
    return defaultState("void_air");
  ProtoChunkSection &sec =
      BaseChunk::sections[static_cast<std::size_t>(sectionIndex(y))];
  if (sec.hasOnlyAir() && state.is(Blocks::AIR))
    return state;
  const int lx = x & 15;
  const int ly = y & 15;
  const int lz = z & 15;
  const BlockState::Id newId = state.id();
  const BlockState::Id oldId = sec.set(
      static_cast<int>(BlockSection::cellIndex(lx, ly, lz)), newId, false,
      resizeMutex);
  if (oldId != newId) {
    const std::uint8_t created =
        createdHeightmapMask_.value.load(std::memory_order_acquire);
    if (created != 0) {
      const std::uint8_t oldHm =
          blockStateFastFlags(oldId) & detail::kStateFlagHeightmapMask;
      const std::uint8_t newHm =
          blockStateFastFlags(newId) & detail::kStateFlagHeightmapMask;
      const std::uint8_t diffMask =
          static_cast<std::uint8_t>((oldHm ^ newHm) & created);
      if (diffMask != 0)
        updateHeightmapsOnBlockChange(lx, y, lz, newHm, diffMask);
    }
  }
  return BlockState::fromId(oldId);
}

void ProtoChunk::setNoiseBiome(int quartX, int quartY, int quartZ,
                               std::string_view biomeId) {
  const int minQuartY = minY_ >> 2;
  const int maxQuartY = (maxY() >> 2) - 1;
  if (quartY < minQuartY || quartY > maxQuartY)
    return;
  const int secIdx = (quartY >> 2) - minSectionY();
  biomes(secIdx).set(quartX & 3, quartY & 3, quartZ & 3, biomeId);
}

void ProtoChunk::recomputeHeightmapColumn(Heightmap &hm, int lx, int lz) {
  const int topY = maxY() - 1;
  bool found = false;
  for (int y = topY; y >= minY_; --y) {
    const BlockState st = getBlockState(lx, y, lz);
    if (hm.matches(st)) {
      // Force full update by calling update from above.
      found = true;
      hm.update(lx, y, lz, st, [this, lx, lz](int, int py, int) {
        return getBlockState(lx, py, lz);
      });
      break;
    }
  }
  if (!found) {
    hm.setRawData(std::vector<std::uint64_t>{}, maxY(),
                  [this](int x, int py, int z) { return getBlockState(x, py, z); });
  }
}

void ProtoChunk::flushDirtyHeightmapSingleColumnLocked(int lx, int lz,
                                                       std::uint8_t mask) const {
  if (mask == 0 || !heightmaps_)
    return;
  HeightmapStorage &hs = *heightmaps_;
  const std::uint8_t created =
      createdHeightmapMask_.value.load(std::memory_order_relaxed);
  std::uint8_t active = static_cast<std::uint8_t>(mask & created);
  if (active == 0)
    return;
  const std::size_t col = static_cast<std::size_t>((lz << 4) | lx);
  hs.dirtyColsMask[col] &= static_cast<std::uint8_t>(~active);

  for (std::uint8_t m = active; m != 0;) {
    const int t = std::countr_zero(m);
    m &= static_cast<std::uint8_t>(m - 1);
    hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, minY_);
  }
  const int colXz = (lz << 4) | lx;
  for (int s = sectionCount() - 1; s >= 0 && active != 0; --s) {
    const ProtoChunkSection &sec = BaseChunk::sections[static_cast<std::size_t>(s)];
    if (sec.hasOnlyAir())
      continue;
    const int baseY = minY_ + (s << 4);
    const SectionStorage *st = sec.storagePtr();
    if (!st) {
      const std::uint8_t flags =
          blockStateFastFlags(sec.singleValue()) & detail::kStateFlagHeightmapMask;
      std::uint8_t hit = static_cast<std::uint8_t>(active & flags);
      if (hit != 0) {
        const int availY = baseY + 16;
        while (hit != 0) {
          const int t = std::countr_zero(hit);
          hit &= static_cast<std::uint8_t>(hit - 1);
          hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, availY);
        }
        active &= static_cast<std::uint8_t>(~flags);
      }
      continue;
    }
    const bool fast8 =
        (std::endian::native == std::endian::little) && st->bits == 8;
    const auto *bytes8 =
        fast8 ? reinterpret_cast<const std::uint8_t *>(st->wordsPtr) : nullptr;
    const BlockState::Id *pal = st->palettePtr;
    for (int ly = 15; ly >= 0 && active != 0; --ly) {
      const std::size_t cell = static_cast<std::size_t>((ly << 8) | colXz);
      const BlockState::Id sid = fast8 ? pal[bytes8[cell]] : st->stateAt(cell);
      if (sid == 0)
        continue;
      const std::uint8_t flags =
          blockStateFastFlags(sid) & detail::kStateFlagHeightmapMask;
      std::uint8_t hit = static_cast<std::uint8_t>(active & flags);
      if (hit != 0) {
        const int availY = baseY + ly + 1;
        while (hit != 0) {
          const int t = std::countr_zero(hit);
          hit &= static_cast<std::uint8_t>(hit - 1);
          hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, availY);
        }
        active &= static_cast<std::uint8_t>(~flags);
      }
    }
  }
}

void ProtoChunk::flushDirtyHeightmapColumnsLocked(std::uint8_t mask) const {
  if (!heightmaps_)
    return;
  HeightmapStorage &hs = *heightmaps_;
  const std::uint8_t created =
      createdHeightmapMask_.value.load(std::memory_order_relaxed);
  const std::uint8_t targetMask =
      static_cast<std::uint8_t>(mask & hs.dirtySummaryMask & created);
  if (targetMask == 0)
    return;
  int highestNonEmptySection = -1;
  for (int s = sectionCount() - 1; s >= 0; --s) {
    if (!BaseChunk::sections[static_cast<std::size_t>(s)].hasOnlyAir()) {
      highestNonEmptySection = s;
      break;
    }
  }
  for (int lz = 0; lz < 16; ++lz) {
    for (int lx = 0; lx < 16; ++lx) {
      const std::size_t col = static_cast<std::size_t>((lz << 4) | lx);
      std::uint8_t active =
          static_cast<std::uint8_t>(hs.dirtyColsMask[col] & targetMask);
      if (active == 0)
        continue;
      hs.dirtyColsMask[col] &= static_cast<std::uint8_t>(~active);
      for (std::uint8_t m = active; m != 0;) {
        const int t = std::countr_zero(m);
        m &= static_cast<std::uint8_t>(m - 1);
        hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, minY_);
      }
      const int colXz = (lz << 4) | lx;
      for (int s = highestNonEmptySection; s >= 0 && active != 0; --s) {
        const ProtoChunkSection &sec = BaseChunk::sections[static_cast<std::size_t>(s)];
        if (sec.hasOnlyAir())
          continue;
        const int baseY = minY_ + (s << 4);
        const SectionStorage *st = sec.storagePtr();
        if (!st) {
          const std::uint8_t flags =
              blockStateFastFlags(sec.singleValue()) & detail::kStateFlagHeightmapMask;
          std::uint8_t hit = static_cast<std::uint8_t>(active & flags);
          if (hit != 0) {
            const int availY = baseY + 16;
            while (hit != 0) {
              const int t = std::countr_zero(hit);
              hit &= static_cast<std::uint8_t>(hit - 1);
              hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, availY);
            }
            active &= static_cast<std::uint8_t>(~flags);
          }
          continue;
        }
        const bool fast8 =
            (std::endian::native == std::endian::little) && st->bits == 8;
        const auto *bytes8 =
            fast8 ? reinterpret_cast<const std::uint8_t *>(st->wordsPtr) : nullptr;
        const BlockState::Id *pal = st->palettePtr;
        for (int ly = 15; ly >= 0 && active != 0; --ly) {
          const std::size_t cell = static_cast<std::size_t>((ly << 8) | colXz);
          const BlockState::Id sid = fast8 ? pal[bytes8[cell]] : st->stateAt(cell);
          if (sid == 0)
            continue;
          const std::uint8_t flags =
              blockStateFastFlags(sid) & detail::kStateFlagHeightmapMask;
          std::uint8_t hit = static_cast<std::uint8_t>(active & flags);
          if (hit != 0) {
            const int availY = baseY + ly + 1;
            while (hit != 0) {
              const int t = std::countr_zero(hit);
              hit &= static_cast<std::uint8_t>(hit - 1);
              hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, availY);
            }
            active &= static_cast<std::uint8_t>(~flags);
          }
        }
      }
    }
  }
  hs.dirtySummaryMask &= static_cast<std::uint8_t>(~targetMask);
}

void ProtoChunk::flushDirtyHeightmaps() const {
  if (createdHeightmapMask_.value.load(std::memory_order_acquire) == 0)
    return;
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  if (heightmaps_ && heightmaps_->dirtySummaryMask != 0)
    flushDirtyHeightmapColumnsLocked(heightmaps_->dirtySummaryMask);
}

bool ProtoChunk::hasDirtyHeightmaps() const {
  if (createdHeightmapMask_.value.load(std::memory_order_acquire) == 0)
    return false;
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  if (!heightmaps_)
    return false;
  if (heightmaps_->dirtySummaryMask != 0)
    return true;
  return std::any_of(heightmaps_->dirtyColsMask.begin(),
                     heightmaps_->dirtyColsMask.end(),
                     [](std::uint8_t m) { return m != 0; });
}

void ProtoChunk::markColumnHeightmapsDirty(int lx, int lz) {
  const std::uint8_t created =
      createdHeightmapMask_.value.load(std::memory_order_acquire);
  if (created == 0)
    return;
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  const std::uint8_t c =
      createdHeightmapMask_.value.load(std::memory_order_relaxed);
  if (c != 0 && heightmaps_) {
    heightmaps_->dirtyColsMask[static_cast<std::size_t>(((lz & 15) << 4) |
                                                        (lx & 15))] |= c;
    heightmaps_->dirtySummaryMask |= c;
  }
}

void ProtoChunk::updateHeightmapsOnBlockChange(int lx, int y, int lz,
                                               std::uint8_t newHm,
                                               std::uint8_t diffMask) {
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  if (!heightmaps_)
    return;
  HeightmapStorage &hs = *heightmaps_;
  const std::uint8_t created =
      createdHeightmapMask_.value.load(std::memory_order_relaxed);
  const std::size_t col =
      static_cast<std::size_t>(((lz & 15) << 4) | (lx & 15));
  const std::uint8_t colDirty = hs.dirtyColsMask[col];
  std::uint8_t todo = static_cast<std::uint8_t>((diffMask & created) & ~colDirty);
  if (todo == 0)
    return;
  const int clx = lx & 15;
  const int clz = lz & 15;
  std::uint8_t newlyDirty = 0;
  while (todo != 0) {
    const int t = std::countr_zero(todo);
    const std::uint8_t bit = static_cast<std::uint8_t>(1u << t);
    todo &= static_cast<std::uint8_t>(~bit);
    Heightmap &hm = *hs.maps[static_cast<std::size_t>(t)];
    const int first = hm.firstAvailable(clx, clz);
    if (y <= first - 2)
      continue;
    if ((newHm & bit) != 0) {
      if (y >= first)
        hm.setHeight(clx, clz, y + 1);
    } else if (first - 1 == y) {
      newlyDirty |= bit;
    }
  }
  if (newlyDirty != 0) {
    hs.dirtyColsMask[col] = static_cast<std::uint8_t>(colDirty | newlyDirty);
    hs.dirtySummaryMask |= newlyDirty;
  }
}

void ProtoChunk::snapshotHeightmap(HeightmapType type,
                                   std::array<int, 256> &outHeights) {
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  HeightmapStorage &hs = ensureHeightmapStorageLocked();
  const std::size_t idx = static_cast<std::size_t>(type);
  const std::uint8_t bit = static_cast<std::uint8_t>(1u << idx);
  if (!hs.maps[idx].has_value()) {
    const std::array<HeightmapType, 1> single{type};
    primeHeightmapsLocked(single);
  } else if ((hs.dirtySummaryMask & bit) != 0) {
    flushDirtyHeightmapColumnsLocked(bit);
  }
  const Heightmap &hm = *hs.maps[idx];
  for (int lz = 0; lz < 16; ++lz) {
    for (int lx = 0; lx < 16; ++lx) {
      outHeights[static_cast<std::size_t>((lz << 4) | lx)] =
          hm.firstAvailable(lx, lz) - 1;
    }
  }
}

Heightmap &ProtoChunk::getOrCreateHeightmapUnprimedLocked(HeightmapType type) {
  HeightmapStorage &hs = ensureHeightmapStorageLocked();
  const std::size_t idx = static_cast<std::size_t>(type);
  if (!hs.maps[idx].has_value()) {
    hs.maps[idx].emplace(type, minY_, height_);
    const std::uint8_t next = static_cast<std::uint8_t>(
        createdHeightmapMask_.value.load(std::memory_order_relaxed) |
        (1u << idx));
    createdHeightmapMask_.value.store(next, std::memory_order_release);
  }
  return *hs.maps[idx];
}

Heightmap &ProtoChunk::getOrCreateHeightmapUnprimed(HeightmapType type) {
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  return getOrCreateHeightmapUnprimedLocked(type);
}

const Heightmap *ProtoChunk::findHeightmap(HeightmapType type) const {
  const std::size_t idx = static_cast<std::size_t>(type);
  const std::uint8_t bit = static_cast<std::uint8_t>(1u << idx);
  if ((createdHeightmapMask_.value.load(std::memory_order_acquire) & bit) == 0)
    return nullptr;
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  if (!heightmaps_ || !heightmaps_->maps[idx].has_value())
    return nullptr;
  if ((heightmaps_->dirtySummaryMask & bit) != 0)
    flushDirtyHeightmapColumnsLocked(bit);
  return &*heightmaps_->maps[idx];
}

void ProtoChunk::setHeightmapData(HeightmapType type,
                                  const std::vector<std::uint64_t> &rawData) {
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  Heightmap &hm = getOrCreateHeightmapUnprimedLocked(type);
  hm.setRawData(rawData, maxY(), [this](int x, int y, int z) {
    return getBlockState(x, y, z);
  });
  const std::uint8_t bit =
      static_cast<std::uint8_t>(1u << static_cast<std::size_t>(type));
  for (std::uint8_t &colMask : heightmaps_->dirtyColsMask)
    colMask &= static_cast<std::uint8_t>(~bit);
  heightmaps_->dirtySummaryMask &= static_cast<std::uint8_t>(~bit);
}

void ProtoChunk::primeHeightmapsLocked(std::span<const HeightmapType> types) {
  if (types.empty())
    return;
  HeightmapStorage &hs = ensureHeightmapStorageLocked();
  flushDirtyHeightmapColumnsLocked(hs.dirtySummaryMask);
  std::uint8_t newlyCreatedMask = 0;
  std::uint8_t created =
      createdHeightmapMask_.value.load(std::memory_order_relaxed);
  for (HeightmapType type : types) {
    const std::size_t idx = static_cast<std::size_t>(type);
    if (!hs.maps[idx].has_value()) {
      hs.maps[idx].emplace(type, minY_, height_);
      const std::uint8_t bit = static_cast<std::uint8_t>(1u << idx);
      created |= bit;
      newlyCreatedMask |= bit;
    }
  }
  if (newlyCreatedMask == 0)
    return;
  createdHeightmapMask_.value.store(created, std::memory_order_release);
  int highestNonEmptySection = -1;
  for (int s = sectionCount() - 1; s >= 0; --s) {
    if (!BaseChunk::sections[static_cast<std::size_t>(s)].hasOnlyAir()) {
      highestNonEmptySection = s;
      break;
    }
  }
  if (highestNonEmptySection < 0)
    return;
  for (int lz = 0; lz < 16; ++lz) {
    for (int lx = 0; lx < 16; ++lx) {
      std::uint8_t active = newlyCreatedMask;
      const int colXz = (lz << 4) | lx;
      for (int s = highestNonEmptySection; s >= 0 && active != 0; --s) {
        const ProtoChunkSection &sec = BaseChunk::sections[static_cast<std::size_t>(s)];
        if (sec.hasOnlyAir())
          continue;
        const int baseY = minY_ + (s << 4);
        const SectionStorage *st = sec.storagePtr();
        if (!st) {
          const std::uint8_t flags =
              blockStateFastFlags(sec.singleValue()) & detail::kStateFlagHeightmapMask;
          std::uint8_t hit = static_cast<std::uint8_t>(active & flags);
          if (hit != 0) {
            const int availY = baseY + 16;
            while (hit != 0) {
              const int t = std::countr_zero(hit);
              hit &= static_cast<std::uint8_t>(hit - 1);
              hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, availY);
            }
            active &= static_cast<std::uint8_t>(~flags);
          }
          continue;
        }
        const bool fast8 =
            (std::endian::native == std::endian::little) && st->bits == 8;
        const auto *bytes8 =
            fast8 ? reinterpret_cast<const std::uint8_t *>(st->wordsPtr) : nullptr;
        const BlockState::Id *pal = st->palettePtr;
        for (int ly = 15; ly >= 0 && active != 0; --ly) {
          const std::size_t cell = static_cast<std::size_t>((ly << 8) | colXz);
          const BlockState::Id sid = fast8 ? pal[bytes8[cell]] : st->stateAt(cell);
          if (sid == 0)
            continue;
          const std::uint8_t flags =
              blockStateFastFlags(sid) & detail::kStateFlagHeightmapMask;
          std::uint8_t hit = static_cast<std::uint8_t>(active & flags);
          if (hit != 0) {
            const int availY = baseY + ly + 1;
            while (hit != 0) {
              const int t = std::countr_zero(hit);
              hit &= static_cast<std::uint8_t>(hit - 1);
              hs.maps[static_cast<std::size_t>(t)]->setHeight(lx, lz, availY);
            }
            active &= static_cast<std::uint8_t>(~flags);
          }
        }
      }
    }
  }
}

void ProtoChunk::primeHeightmaps(std::span<const HeightmapType> types) {
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  primeHeightmapsLocked(types);
}

int ProtoChunk::getHeight(HeightmapType type, int x, int z) {
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  HeightmapStorage &hs = ensureHeightmapStorageLocked();
  const int lx = x & 15;
  const int lz = z & 15;
  const std::size_t idx = static_cast<std::size_t>(type);
  const std::uint8_t bit = static_cast<std::uint8_t>(1u << idx);
  if (!hs.maps[idx].has_value()) {
    const std::array<HeightmapType, 1> single{type};
    primeHeightmapsLocked(single);
  } else {
    const std::size_t col = static_cast<std::size_t>((lz << 4) | lx);
    const std::uint8_t colDirty = hs.dirtyColsMask[col];
    if ((colDirty & bit) != 0)
      flushDirtyHeightmapSingleColumnLocked(lx, lz, colDirty);
  }
  return hs.maps[idx]->firstAvailable(lx, lz) - 1;
}

std::optional<std::array<Heightmap, 4>> ProtoChunk::takeFinalHeightmaps() {
  static constexpr std::array<HeightmapType, 4> kFinalTypes = {
      HeightmapType::WorldSurface,
      HeightmapType::OceanFloor,
      HeightmapType::MotionBlocking,
      HeightmapType::MotionBlockingNoLeaves,
  };
  std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
  primeHeightmapsLocked(kFinalTypes);
  if (!heightmaps_)
    return std::nullopt;
  HeightmapStorage &hs = *heightmaps_;
  flushDirtyHeightmapColumnsLocked(hs.dirtySummaryMask);
  for (HeightmapType t : kFinalTypes) {
    if (!hs.maps[static_cast<std::size_t>(t)].has_value())
      return std::nullopt;
  }
  std::array<Heightmap, 4> out{
      std::move(*hs.maps[static_cast<std::size_t>(kFinalTypes[0])]),
      std::move(*hs.maps[static_cast<std::size_t>(kFinalTypes[1])]),
      std::move(*hs.maps[static_cast<std::size_t>(kFinalTypes[2])]),
      std::move(*hs.maps[static_cast<std::size_t>(kFinalTypes[3])]),
  };
  std::uint8_t clearedMask = 0;
  std::uint8_t created =
      createdHeightmapMask_.value.load(std::memory_order_relaxed);
  for (HeightmapType t : kFinalTypes) {
    const std::size_t idx = static_cast<std::size_t>(t);
    const std::uint8_t bit = static_cast<std::uint8_t>(1u << idx);
    hs.maps[idx].reset();
    created &= static_cast<std::uint8_t>(~bit);
    clearedMask |= bit;
  }
  createdHeightmapMask_.value.store(created, std::memory_order_release);
  if (created == 0) {
    heightmaps_.reset();
  } else {
    for (std::uint8_t &colMask : hs.dirtyColsMask)
      colMask &= static_cast<std::uint8_t>(~clearedMask);
    hs.dirtySummaryMask &= static_cast<std::uint8_t>(~clearedMask);
  }
  return out;
}

void ProtoChunk::markPosForPostprocessing(int x, int y, int z) {
  if (isOutsideBuildHeight(y))
    return;
  const int secIdx = sectionIndex(y);
  ensurePostProcessing()[static_cast<std::size_t>(secIdx)].push_back(
      packOffsetCoordinates(x, y, z));
}

void ProtoChunk::addPackedPostProcess(std::span<const std::int16_t> offsets,
                                      int secIdx) {
  if (offsets.empty() || secIdx < 0 || secIdx >= sectionCount())
    return;
  auto &dst = ensurePostProcessing()[static_cast<std::size_t>(secIdx)];
  dst.insert(dst.end(), offsets.begin(), offsets.end());
}

void ProtoChunk::clearPostProcessing() {
  postProcessing_.reset();
}

CarvingMask &ProtoChunk::getOrCreateCarvingMask() {
  if (!carvingMask_)
    carvingMask_.emplace(minY_, height_);
  return *carvingMask_;
}

void ProtoChunk::setCarvingMask(CarvingMask mask) {
  carvingMask_ = std::move(mask);
}

const std::vector<std::int64_t> &
ProtoChunk::structureReferences(std::string_view structureId) const {
  static const std::vector<std::int64_t> empty;
  auto it = structureReferences_.find(structureId);
  return it == structureReferences_.end() ? empty : it->second;
}

void ProtoChunk::addStructureReference(std::string_view structureId,
                                       std::int64_t packedStartChunkPos) {
  auto &vec = structureReferences_[std::string(structureId)];
  if (std::find(vec.begin(), vec.end(), packedStartChunkPos) == vec.end())
    vec.push_back(packedStartChunkPos);
}

void ProtoChunkMemoryUsage::add(const ProtoChunkMemoryUsage &o) noexcept {
  chunkObject += o.chunkObject;
  sectionsArray += o.sectionsArray;
  lightLayerBuffers += o.lightLayerBuffers;
  paletteIndexWords += o.paletteIndexWords;
  paletteEntries += o.paletteEntries;
  biomePaletteVectors += o.biomePaletteVectors;
  biomeStrings += o.biomeStrings;
  heightmapObjects += o.heightmapObjects;
  heightmapData += o.heightmapData;
  carvingMask += o.carvingMask;
  postProcessing += o.postProcessing;
  ticks += o.ticks;
  entities += o.entities;
  blockEntities += o.blockEntities;
  movingPistons += o.movingPistons;
  structureReferences += o.structureReferences;
}

std::size_t ProtoChunkMemoryUsage::heapTotal() const noexcept {
  return sectionsArray + lightLayerBuffers + paletteIndexWords +
         paletteEntries + biomePaletteVectors + biomeStrings + heightmapData +
         carvingMask + postProcessing + ticks + entities + blockEntities +
         movingPistons + structureReferences;
}

ProtoChunkMemoryUsage ProtoChunk::memoryUsage() const {
  ProtoChunkMemoryUsage usage;
  usage.chunkObject = sizeof(ProtoChunk);
  usage.sectionsArray = sizeof(BaseChunk::sections);
  for (int i = 0; i < sectionCount(); ++i) {
    const BlockSection &section =
        BaseChunk::sections[static_cast<std::size_t>(i)];
    if (section.storagePtr()) {
      usage.paletteIndexWords += section.blocks.heapBytes();
    }
    usage.biomePaletteVectors +=
        biomeSections[static_cast<std::size_t>(i)].heapBytes();
    usage.lightLayerBuffers +=
        section.blockLight.heapBytes() + section.skyLight.heapBytes();
  }
  {
    std::lock_guard<std::mutex> hlock(heightmapMutex_.m);
    if (heightmaps_) {
      usage.heightmapData += sizeof(HeightmapStorage);
      for (const auto &heightmap : heightmaps_->maps) {
        if (!heightmap)
          continue;
        usage.heightmapObjects += sizeof(Heightmap);
        usage.heightmapData += heightmap->heapBytes();
      }
    }
  }
  if (carvingMask_)
    usage.carvingMask = carvingMask_->memoryBytes();
  usage.postProcessing = 0;
  if (postProcessing_) {
    usage.postProcessing += sizeof(PostProcessingArray);
    for (int i = 0; i < sectionCount(); ++i)
      usage.postProcessing +=
          (*postProcessing_)[static_cast<std::size_t>(i)].capacity() *
          sizeof(std::int16_t);
  }
  usage.ticks = blockTicks_.capacity() * sizeof(terrain::SavedTick) +
                fluidTicks_.capacity() * sizeof(terrain::SavedTick);
  usage.entities = entities_.capacity() * sizeof(nbt::Tag);
  usage.blockEntities = pendingBlockEntities_.capacity() * sizeof(nbt::Tag);
  usage.movingPistons =
      movingPistons_.capacity() * sizeof(terrain::MovingPistonEntity);
  for (const auto &entry : structureReferences_) {
    usage.structureReferences += entry.first.capacity() + 1 +
                                 sizeof(std::vector<std::int64_t>) + 32;
    usage.structureReferences += entry.second.capacity() * sizeof(std::int64_t);
  }
  return usage;
}

namespace {

nbt::Tag makeIntTag(std::int32_t v) { return nbt::Tag::makeInt(v); }

nbt::Tag makeByteTag(std::int8_t v) { return nbt::Tag::makeByte(v); }

nbt::Tag makeShortTag(std::int16_t v) { return nbt::Tag::makeShort(v); }

nbt::Tag makeLongTag(std::int64_t v) { return nbt::Tag::makeLong(v); }

nbt::Tag makeStringTag(std::string s) { return nbt::Tag::makeString(s); }

void addCompoundField(nbt::Tag &compound, std::string key, nbt::Tag value) {
  compound.put(std::move(key), std::move(value));
}

nbt::Tag makeBlockStatePaletteEntry(const BlockState &state) {
  nbt::Tag entry = nbt::Tag::makeCompound();
  addCompoundField(entry, "Name", makeStringTag(std::string(state.name())));
  auto props = state.properties();
  if (!props.empty()) {
    nbt::Tag pTag = nbt::Tag::makeCompound();
    for (auto &[k, v] : props)
      addCompoundField(pTag, k, makeStringTag(v));
    addCompoundField(entry, "Properties", std::move(pTag));
  }
  return entry;
}

terrain::PackedBlockStates packBlockContainer(const BlockPalettedContainer &blocks) {
  terrain::PackedBlockStates packed;
  if (blocks.isSingle()) {
    const BlockState st = BlockState::fromId(blocks.singleValue());
    terrain::PaletteEntry pe;
    pe.name = std::string(st.name());
    pe.properties = st.properties();
    pe.state = st;
    pe.supported = true;
    packed.palette.push_back(std::move(pe));
    packed.bitsPerEntry = 0;
    return packed;
  }

  // BlockSection 的运行时存储是“调色板 + 索引”，Anvil 需要“调色板 + 非跨字
  // 位打包”；这里按格子顺序重建调色板（首次出现顺序），保留旧输出字节语义。
  std::array<std::uint16_t, 4096> cellIndices{};
  phmap::flat_hash_map<BlockState::Id, std::uint16_t> lookup;
  lookup.reserve(32);
  for (std::size_t i = 0; i < 4096; ++i) {
    const BlockState st = BlockState::fromId(blocks.get(i));
    auto [it, inserted] = lookup.emplace(
        st.id(), static_cast<std::uint16_t>(packed.palette.size()));
    if (inserted) {
      terrain::PaletteEntry entry;
      entry.name = std::string(st.name());
      entry.properties = st.properties();
      entry.state = st;
      entry.supported = true;
      packed.palette.push_back(std::move(entry));
    }
    cellIndices[i] = it->second;
  }
  if (packed.palette.size() <= 1) {
    packed.bitsPerEntry = 0;
    return packed;
  }
  const unsigned bits = std::max(
      4u, static_cast<unsigned>(std::bit_width(packed.palette.size() - 1)));
  packed.bitsPerEntry = static_cast<int>(bits);
  const std::size_t perLong = 64u / bits;
  const std::size_t longCount = (4096u + perLong - 1u) / perLong;
  packed.data.assign(longCount, 0ull);
  for (std::size_t i = 0; i < 4096; ++i) {
    packed.data[i / perLong] |=
        static_cast<std::uint64_t>(cellIndices[i]) << ((i % perLong) * bits);
  }
  return packed;
}

bool isUniformOrdinaryAirSection(const ProtoChunkSection &sec) noexcept {
  return sec.blocks.isSingle() &&
         BlockState::fromId(sec.blocks.singleValue()).is(Blocks::AIR);
}

terrain::PackedBlockStates packSectionBlocks(const ProtoChunkSection &sec) {
  // 对齐 Java 26.1 `SerializableChunkData.write` (line 437)：
  // 仅当区段为均匀的普通 `minecraft:air` 时走 O(1) 快捷路径；
  // `minecraft:cave_air` / `minecraft:void_air`（即便 `hasOnlyAir()` 为真）必须保留真实调色板。
  if (isUniformOrdinaryAirSection(sec)) {
    terrain::PackedBlockStates packed;
    const BlockState air{};
    terrain::PaletteEntry pe;
    pe.name = std::string(air.name());
    pe.state = air;
    pe.supported = true;
    packed.palette.push_back(std::move(pe));
    packed.bitsPerEntry = 0;
    return packed;
  }
  return packBlockContainer(sec.blocks);
}

nbt::Tag makeBlockStatesTag(const terrain::PackedBlockStates &packed) {
  nbt::Tag container = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> palItems;
  palItems.reserve(packed.palette.size());
  for (const auto &entry : packed.palette)
    palItems.push_back(makeBlockStatePaletteEntry(entry.state));
  addCompoundField(container, "palette",
                   nbt::Tag::makeList(10, std::move(palItems)));
  if (!packed.data.empty()) {
    std::vector<std::int64_t> longs;
    longs.reserve(packed.data.size());
    for (std::uint64_t w : packed.data)
      longs.push_back(static_cast<std::int64_t>(w));
    addCompoundField(container, "data",
                     nbt::Tag::makeLongArray(std::move(longs)));
  }
  return container;
}

nbt::Tag makeBiomesTagFromPacked(std::vector<std::string> &&palette,
                                 const std::vector<std::uint64_t> &data) {
  nbt::Tag container = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> palItems;
  palItems.reserve(palette.size());
  for (std::string &name : palette)
    palItems.push_back(makeStringTag(std::move(name)));
  addCompoundField(container, "palette",
                   nbt::Tag::makeList(8, std::move(palItems)));
  if (!data.empty()) {
    std::vector<std::int64_t> longs;
    longs.reserve(data.size());
    for (std::uint64_t w : data)
      longs.push_back(static_cast<std::int64_t>(w));
    addCompoundField(container, "data",
                     nbt::Tag::makeLongArray(std::move(longs)));
  }
  return container;
}

nbt::Tag makeBiomesTag(const BiomePaletteContainer &biomes) {
  std::vector<std::string> palette;
  std::vector<std::uint64_t> data;
  int bits = 0;
  biomes.pack(palette, data, bits);
  return makeBiomesTagFromPacked(std::move(palette), data);
}

nbt::Tag makeBiomesTagFromStorage(const BiomePalettedContainer &storage) {
  std::vector<std::string> palette;
  std::vector<std::uint64_t> data;
  int bits = 0;
  BiomePaletteContainer::packStorage(storage, palette, data, bits);
  return makeBiomesTagFromPacked(std::move(palette), data);
}

nbt::Tag makeSavedTickList(const std::vector<terrain::SavedTick> &ticks) {
  std::vector<nbt::Tag> items;
  items.reserve(ticks.size());
  for (const terrain::SavedTick &tick : ticks) {
    nbt::Tag entry = nbt::Tag::makeCompound();
    addCompoundField(entry, "i", makeStringTag(tick.id));
    addCompoundField(entry, "x", makeIntTag(tick.x));
    addCompoundField(entry, "y", makeIntTag(tick.y));
    addCompoundField(entry, "z", makeIntTag(tick.z));
    addCompoundField(entry, "t", makeIntTag(tick.delay));
    addCompoundField(entry, "p", makeIntTag(tick.priority));
    items.push_back(std::move(entry));
  }
  return nbt::Tag::makeList(ticks.empty() ? 0 : 10, std::move(items));
}

} // namespace

nbt::RootTag encodeProtoChunkToNbt(const ProtoChunk &chunk,
                                   std::int64_t lastUpdateTime) {
  const ChunkStatus &status = ChunkStatus::byId(chunk.persistedStatus());
  nbt::RootTag root{"", nbt::Tag::makeCompound()};
  addCompoundField(root.value, "DataVersion", makeIntTag(4786));
  addCompoundField(root.value, "xPos", makeIntTag(chunk.pos().x));
  addCompoundField(root.value, "yPos", makeIntTag(chunk.minSectionY()));
  addCompoundField(root.value, "zPos", makeIntTag(chunk.pos().z));
  addCompoundField(root.value, "LastUpdate", makeLongTag(lastUpdateTime));
  addCompoundField(root.value, "InhabitedTime",
                   makeLongTag(chunk.inhabitedTime()));
  addCompoundField(root.value, "Status",
                   makeStringTag(std::string(status.name())));

  nbt::Tag sectionsTag = nbt::Tag::makeList(10);
  sectionsTag.asList().reserve(chunk.sections().size());
  for (std::size_t secIdx = 0; secIdx < chunk.sections().size(); ++secIdx) {
    const ProtoChunkSection &sec = chunk.sections()[secIdx];
    nbt::Tag secTag = nbt::Tag::makeCompound();
    addCompoundField(secTag, "Y", makeByteTag(sec.sectionY()));
    addCompoundField(secTag, "block_states",
                     makeBlockStatesTag(packSectionBlocks(sec)));
    addCompoundField(secTag, "biomes",
                     makeBiomesTag(chunk.biomes(static_cast<int>(secIdx),
                                                chunk.defaultBiome())));
    if (sec.blockLight) {
      const auto &layer = *sec.blockLight;
      std::vector<std::int8_t> bytes(
          reinterpret_cast<const std::int8_t *>(layer.data()),
          reinterpret_cast<const std::int8_t *>(layer.data()) + layer.size());
      addCompoundField(secTag, "BlockLight",
                       nbt::Tag::makeByteArray(std::move(bytes)));
    }
    if (sec.skyLight) {
      const auto &skyLayer = *sec.skyLight;
      std::vector<std::int8_t> bytes(
          reinterpret_cast<const std::int8_t *>(skyLayer.data()),
          reinterpret_cast<const std::int8_t *>(skyLayer.data()) +
              skyLayer.size());
      addCompoundField(secTag, "SkyLight",
                       nbt::Tag::makeByteArray(std::move(bytes)));
    }
    sectionsTag.asList().push_back(std::move(secTag));
  }
  addCompoundField(root.value, "sections", std::move(sectionsTag));

  if (chunk.isLightCorrect())
    addCompoundField(root.value, "isLightOn", makeByteTag(1));

  addCompoundField(
      root.value, "block_entities",
      nbt::Tag::makeList(chunk.pendingBlockEntities().empty() ? 0 : 10,
                         chunk.pendingBlockEntities()));

  if (status.chunkType() == ChunkType::ProtoChunk) {
    addCompoundField(
        root.value, "entities",
        nbt::Tag::makeList(chunk.entities().empty() ? 0 : 10, chunk.entities()));

    if (const CarvingMask *mask = chunk.carvingMask(); mask && !mask->empty()) {
      auto words = mask->toLongArray();
      if (!words.empty()) {
        std::vector<std::int64_t> longs;
        longs.reserve(words.size());
        for (std::uint64_t w : words)
          longs.push_back(static_cast<std::int64_t>(w));
        addCompoundField(root.value, "carving_mask",
                         nbt::Tag::makeLongArray(std::move(longs)));
      }
    }
  }

  addCompoundField(root.value, "block_ticks",
                   makeSavedTickList(chunk.blockTicks()));
  addCompoundField(root.value, "fluid_ticks",
                   makeSavedTickList(chunk.fluidTicks()));

  nbt::Tag postProcTag = nbt::Tag::makeList(9);
  auto &postProcList = postProcTag.asList();
  postProcList.reserve(chunk.postProcessing().size());
  for (const auto &secList : chunk.postProcessing()) {
    std::vector<nbt::Tag> inner;
    inner.reserve(secList.size());
    for (std::int16_t packedOffset : secList)
      inner.push_back(makeShortTag(packedOffset));
    postProcList.push_back(
        nbt::Tag::makeList(secList.empty() ? 0 : 2, std::move(inner)));
  }
  addCompoundField(root.value, "PostProcessing", std::move(postProcTag));

  nbt::Tag hmTag = nbt::Tag::makeCompound();
  for (HeightmapType hmType : status.heightmapsAfter()) {
    if (const Heightmap *hm = chunk.findHeightmap(hmType)) {
      std::vector<std::int64_t> longs;
      longs.reserve(hm->rawData().size());
      for (std::uint64_t w : hm->rawData())
        longs.push_back(static_cast<std::int64_t>(w));
      addCompoundField(hmTag, std::string(heightmapSerializationKey(hmType)),
                       nbt::Tag::makeLongArray(std::move(longs)));
    }
  }
  addCompoundField(root.value, "Heightmaps", std::move(hmTag));

  addCompoundField(
      root.value, "structures",
      encodeChunkStructureDataTag(findChunkStructureData(chunk),
                                  &chunk.allStructureReferences()));

  // 对齐 26.1 `SerializableChunkData.write` / `BlendingData.Packed.CODEC`:
  // 将 `blending_data`（min_section, max_section, 可选 16 项 heights）编码回区块根 NBT。
  if (chunk.hasBlendingData()) {
    if (const auto *bdata =
            static_cast<const BlendingData *>(chunk.blendingDataRaw().get())) {
      addCompoundField(root.value, "blending_data",
                       encodeBlendingDataTag(*bdata));
    }
  }
  // 对齐 26.1 `SerializableChunkData.write` / `BelowZeroRetrogen.CODEC`:
  if (const BelowZeroRetrogen *bzr = chunk.belowZeroRetrogen()) {
    addCompoundField(root.value, "below_zero_retrogen",
                     encodeBelowZeroRetrogenTag(*bzr));
  }
  return root;
}

void replaceOldBedrock(ProtoChunk &chunk) {
  const int baseX = chunk.pos().x << 4;
  const int baseZ = chunk.pos().z << 4;
  const BlockState deepslate = Blocks::DEEPSLATE.defaultState();
  for (int y = 0; y <= 4; ++y) {
    if (chunk.isOutsideBuildHeight(y))
      continue;
    for (int z = 0; z < 16; ++z) {
      for (int x = 0; x < 16; ++x) {
        if (chunk.getBlockState(baseX + x, y, baseZ + z).is(Blocks::BEDROCK)) {
          chunk.setBlockState(baseX + x, y, baseZ + z, deepslate);
        }
      }
    }
  }
}

void applyBedrockMask(const BelowZeroRetrogen &retrogen, ProtoChunk &chunk) {
  const int baseX = chunk.pos().x << 4;
  const int baseZ = chunk.pos().z << 4;
  const int minY = std::max(chunk.minY(), chunk.generationMinY());
  const int maxYExcl = std::min(chunk.maxY(), chunk.generationMaxY());
  const BlockState air = Blocks::AIR.defaultState();
  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      if (!retrogen.hasBedrockHole(x, z))
        continue;
      for (int y = minY; y < maxYExcl; ++y) {
        chunk.setBlockState(baseX + x, y, baseZ + z, air);
      }
    }
  }
}

std::shared_ptr<const BlendingData>
decodeBlendingDataTag(const nbt::Tag &bdTag) {
  if (!bdTag.isCompound())
    return nullptr;
  const nbt::Tag *minSecTag = bdTag.get("min_section");
  const nbt::Tag *maxSecTag = bdTag.get("max_section");
  if (!minSecTag || !maxSecTag || !minSecTag->isInteger() ||
      !maxSecTag->isInteger()) {
    return nullptr;
  }
  const int minSecVal = static_cast<int>(minSecTag->asNumber());
  const int maxSecVal = static_cast<int>(maxSecTag->asNumber());
  if (maxSecVal <= minSecVal)
    return nullptr;
  auto bdata = std::make_shared<BlendingData>(minSecVal, maxSecVal - minSecVal);
  if (const nbt::Tag *heightsTag = bdTag.get("heights")) {
    if (heightsTag->isList()) {
      const auto &list = heightsTag->asList();
      if (list.size() !=
          static_cast<std::size_t>(BlendingData::kCellColumnCount)) {
        return nullptr;
      }
      bool validHeights = true;
      for (std::size_t i = 0; i < list.size(); ++i) {
        const nbt::Tag &el = list[i];
        if (el.isDouble() || el.isFloat()) {
          bdata->heights[i] = el.asReal();
        } else if (el.isInteger()) {
          bdata->heights[i] = static_cast<double>(el.asNumber());
        } else {
          validHeights = false;
          break;
        }
      }
      if (!validHeights)
        bdata->heights.fill(BlendingData::kNoValue);
    }
  }
  return bdata;
}

nbt::Tag encodeBlendingDataTag(const BlendingData &bd) {
  nbt::Tag bdTag = nbt::Tag::makeCompound();
  addCompoundField(bdTag, "min_section", makeIntTag(bd.minSectionY));
  addCompoundField(bdTag, "max_section",
                   makeIntTag(bd.minSectionY + bd.sectionCount));
  bool hasAnyHeight = false;
  for (double h : bd.heights) {
    if (h != BlendingData::kNoValue) {
      hasAnyHeight = true;
      break;
    }
  }
  if (hasAnyHeight) {
    std::vector<nbt::Tag> heightList;
    heightList.reserve(BlendingData::kCellColumnCount);
    for (double h : bd.heights)
      heightList.push_back(nbt::Tag::makeDouble(h));
    addCompoundField(bdTag, "heights",
                     nbt::Tag::makeList(6, std::move(heightList)));
  }
  return bdTag;
}

std::optional<BelowZeroRetrogen>
decodeBelowZeroRetrogenTag(const nbt::Tag &bzrTag) {
  if (!bzrTag.isCompound())
    return std::nullopt;
  const nbt::Tag *targetTag = bzrTag.get("target_status");
  if (!targetTag || !targetTag->isString())
    return std::nullopt;
  const ChunkStatus *cs = ChunkStatus::byName(targetTag->asStringView());
  if (!cs || cs->id() == ChunkStatusId::Empty)
    return std::nullopt;
  BelowZeroRetrogen retrogen;
  retrogen.targetStatus = cs->id();
  if (const nbt::Tag *maskTag = bzrTag.get("missing_bedrock");
      maskTag && maskTag->isLongArray()) {
    const auto &longs = maskTag->asLongs();
    const std::size_t n = std::min<std::size_t>(longs.size(), 4u);
    for (std::size_t i = 0; i < n; ++i)
      retrogen.missingBedrock[i] = static_cast<std::uint64_t>(longs[i]);
  }
  return retrogen;
}

nbt::Tag encodeBelowZeroRetrogenTag(const BelowZeroRetrogen &bzr) {
  nbt::Tag bzrTag = nbt::Tag::makeCompound();
  const ChunkStatus &target = ChunkStatus::byId(bzr.targetStatus);
  addCompoundField(bzrTag, "target_status",
                   makeStringTag(std::string(target.name())));
  if (bzr.hasBedrockHoles()) {
    std::size_t len = bzr.missingBedrock.size();
    while (len > 0 && bzr.missingBedrock[len - 1] == 0ULL)
      --len;
    std::vector<std::int64_t> longs;
    longs.reserve(len);
    for (std::size_t i = 0; i < len; ++i)
      longs.push_back(static_cast<std::int64_t>(bzr.missingBedrock[i]));
    addCompoundField(bzrTag, "missing_bedrock",
                     nbt::Tag::makeLongArray(std::move(longs)));
  }
  return bzrTag;
}

std::optional<ProtoChunk>
decodeProtoChunkFromDecoded(const terrain::DecodedChunk &decoded, int minY,
                            int height, std::string &error) {
  error.clear();
  if (decoded.status != terrain::DecodeStatus::Ok) {
    error = decoded.detail.empty() ? "decoded chunk failed" : decoded.detail;
    return std::nullopt;
  }
  const ChunkStatus *cs = ChunkStatus::byName(decoded.statusName);
  if (!cs) {
    error = "unknown chunk Status: " + decoded.statusName;
    return std::nullopt;
  }
  ProtoChunk chunk({decoded.chunkX, decoded.chunkZ}, minY, height);
  chunk.setPersistedStatus(cs->id());
  chunk.setLightCorrect(decoded.isLightOn);
  chunk.setInhabitedTime(decoded.inhabitedTime);

  const int minSec = chunk.minSectionY();
  const int secCount = chunk.sectionCount();
  for (const terrain::Section &srcSec : decoded.sections) {
    const int idx = static_cast<int>(srcSec.y) - minSec;
    if (idx < 0 || idx >= secCount)
      continue;
    ProtoChunkSection &dstSec = chunk.section(idx);
    if (srcSec.blockStates) {
      const auto &bs = *srcSec.blockStates;
      if (bs.bitsPerEntry == 0) {
        if (!bs.palette.empty() && !bs.palette[0].state.is(Blocks::AIR)) {
          for (int ly = 0; ly < 16; ++ly) {
            for (int lz = 0; lz < 16; ++lz) {
              for (int lx = 0; lx < 16; ++lx)
                dstSec.setBlockState(lx, ly, lz, bs.palette[0].state);
            }
          }
        }
      } else {
        for (std::size_t cell = 0; cell < terrain::PackedBlockStates::CellCount;
             ++cell) {
          const std::size_t palIdx = bs.cell(cell);
          if (palIdx >= bs.palette.size()) {
            error = "block state palette index out of range";
            return std::nullopt;
          }
          const BlockState &st = bs.palette[palIdx].state;
          if (!st.is(Blocks::AIR)) {
            const int lx = static_cast<int>(cell & 15u);
            const int lz = static_cast<int>((cell >> 4u) & 15u);
            const int ly = static_cast<int>((cell >> 8u) & 15u);
            dstSec.setBlockState(lx, ly, lz, st);
          }
        }
      }
    }
    if (srcSec.biomes) {
      std::string bioErr;
      if (!chunk.biomes(static_cast<int>(idx), chunk.defaultBiome())
               .unpack(srcSec.biomes->palette, srcSec.biomes->data, bioErr)) {
        error = bioErr;
        return std::nullopt;
      }
    }
    if (srcSec.blockLight)
      dstSec.blockLight.emplace() = *srcSec.blockLight;
    else
      dstSec.blockLight.reset();
    if (srcSec.skyLight)
      dstSec.skyLight.emplace() = *srcSec.skyLight;
    else
      dstSec.skyLight.reset();
  }

  if (!decoded.carvingMask.empty()) {
    chunk.setCarvingMask(
        CarvingMask::fromLongArray(decoded.carvingMask, minY, height));
  }
  for (std::size_t i = 0;
       i < decoded.postProcessing.size() && i < static_cast<std::size_t>(secCount);
       ++i) {
    chunk.addPackedPostProcess(decoded.postProcessing[i], static_cast<int>(i));
  }
  for (const auto &[hmType, data] : decoded.heightmaps) {
    chunk.setHeightmapData(hmType, data);
  }
  chunk.blockTicks() = decoded.blockTicks;
  chunk.fluidTicks() = decoded.fluidTicks;
  chunk.movingPistons() = decoded.movingPistons;
  chunk.pendingBlockEntities() = decoded.blockEntities;
  chunk.entities() = decoded.entities;

  if (const nbt::Tag *structures = decoded.root.value.get("structures")) {
    if (const nbt::Tag *refs = structures->get("References");
        refs && refs->isCompound()) {
      for (const auto &[structId, arrTag] : refs->asCompound()) {
        if (arrTag.isLongArray()) {
          for (std::int64_t packedPos : arrTag.asLongs())
            chunk.addStructureReference(structId, packedPos);
        }
      }
    }
    ChunkStructureData parsed = decodeChunkStructureDataTag(*structures);
    if (!parsed.starts.empty() || !parsed.references.empty())
      chunkStructureData(chunk) = std::move(parsed);
  }

  // 对齐 26.1 `SerializableChunkData.parse` / `BlendingData.Packed.CODEC`:
  // 解码区块根上的 `blending_data` 复合标签并挂载到 `BaseChunk::blendingDataRaw()`。
  if (const nbt::Tag *bdTag = decoded.root.value.get("blending_data")) {
    if (auto bdata = decodeBlendingDataTag(*bdTag))
      chunk.setBlendingDataRaw(std::move(bdata));
  }
  // 对齐 26.1 `SerializableChunkData.parse` / `read` (lines 278-282) 与 `BelowZeroRetrogen.CODEC`：
  // `setBelowZeroRetrogen` 在 `setPersistedStatus` 之前生效，若持久化状态已达到或超过
  // `target_status`，则清除升级状态而非继续保留 `below_zero_retrogen`。
  if (const nbt::Tag *bzrTag = decoded.root.value.get("below_zero_retrogen")) {
    if (auto bzr = decodeBelowZeroRetrogenTag(*bzrTag)) {
      if (static_cast<int>(chunk.persistedStatus()) <
          static_cast<int>(bzr->targetStatus)) {
        chunk.setBelowZeroRetrogen(std::move(*bzr));
      }
    }
  }
  return std::optional<ProtoChunk>(std::move(chunk));
}

std::optional<ChunkStatusId>
peekPersistedChunkStatus(std::span<const std::uint8_t> nbtBytes) noexcept {
  std::size_t off = 0;
  const auto readU8 = [&](std::uint8_t &out) noexcept -> bool {
    if (off >= nbtBytes.size())
      return false;
    out = nbtBytes[off++];
    return true;
  };
  const auto readU16 = [&](std::uint16_t &out) noexcept -> bool {
    if (nbtBytes.size() - off < 2)
      return false;
    out = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(nbtBytes[off]) << 8) | nbtBytes[off + 1]);
    off += 2;
    return true;
  };
  const auto readI32 = [&](std::int32_t &out) noexcept -> bool {
    if (nbtBytes.size() - off < 4)
      return false;
    const std::uint32_t u =
        (static_cast<std::uint32_t>(nbtBytes[off]) << 24) |
        (static_cast<std::uint32_t>(nbtBytes[off + 1]) << 16) |
        (static_cast<std::uint32_t>(nbtBytes[off + 2]) << 8) |
        static_cast<std::uint32_t>(nbtBytes[off + 3]);
    off += 4;
    out = static_cast<std::int32_t>(u);
    return true;
  };
  const auto skipBytes = [&](std::size_t n) noexcept -> bool {
    if (nbtBytes.size() - off < n)
      return false;
    off += n;
    return true;
  };
  auto skipPayload = [&](auto &self, std::uint8_t type, int depth) noexcept
      -> bool {
    if (depth > 512)
      return false;
    switch (type) {
    case 1: // Byte
      return skipBytes(1);
    case 2: // Short
      return skipBytes(2);
    case 3: // Int
    case 5: // Float
      return skipBytes(4);
    case 4: // Long
    case 6: // Double
      return skipBytes(8);
    case 7: { // ByteArray
      std::int32_t n = 0;
      if (!readI32(n) || n < 0)
        return false;
      return skipBytes(static_cast<std::size_t>(n));
    }
    case 8: { // String
      std::uint16_t n = 0;
      if (!readU16(n))
        return false;
      return skipBytes(n);
    }
    case 9: { // List
      std::uint8_t elemType = 0;
      std::int32_t n = 0;
      if (!readU8(elemType) || !readI32(n))
        return false;
      if (n <= 0)
        return true;
      for (std::int32_t i = 0; i < n; ++i) {
        if (!self(self, elemType, depth + 1))
          return false;
      }
      return true;
    }
    case 10: { // Compound
      for (;;) {
        std::uint8_t childType = 0;
        if (!readU8(childType))
          return false;
        if (childType == 0)
          return true;
        std::uint16_t nameLen = 0;
        if (!readU16(nameLen) || !skipBytes(nameLen))
          return false;
        if (!self(self, childType, depth + 1))
          return false;
      }
    }
    case 11: { // IntArray
      std::int32_t n = 0;
      if (!readI32(n) || n < 0)
        return false;
      const std::size_t count = static_cast<std::size_t>(n);
      if (count > (nbtBytes.size() - off) / 4)
        return false;
      off += count * 4;
      return true;
    }
    case 12: { // LongArray
      std::int32_t n = 0;
      if (!readI32(n) || n < 0)
        return false;
      const std::size_t count = static_cast<std::size_t>(n);
      if (count > (nbtBytes.size() - off) / 8)
        return false;
      off += count * 8;
      return true;
    }
    default:
      return false;
    }
  };

  std::uint8_t rootType = 0;
  std::uint16_t rootNameLen = 0;
  if (!readU8(rootType) || rootType != 10 || !readU16(rootNameLen) ||
      !skipBytes(rootNameLen))
    return std::nullopt;

  for (;;) {
    std::uint8_t tagType = 0;
    if (!readU8(tagType) || tagType == 0)
      return std::nullopt;
    std::uint16_t nameLen = 0;
    if (!readU16(nameLen) || nbtBytes.size() - off < nameLen)
      return std::nullopt;
    const std::string_view name(
        reinterpret_cast<const char *>(nbtBytes.data() + off), nameLen);
    off += nameLen;
    if (tagType == 8 && name == "Status") {
      std::uint16_t valLen = 0;
      if (!readU16(valLen) || nbtBytes.size() - off < valLen)
        return std::nullopt;
      const std::string_view statusSv(
          reinterpret_cast<const char *>(nbtBytes.data() + off), valLen);
      const ChunkStatus *cs = ChunkStatus::byName(statusSv);
      return cs ? std::optional<ChunkStatusId>(cs->id()) : std::nullopt;
    }
    if (!skipPayload(skipPayload, tagType, 1))
      return std::nullopt;
  }
}

std::optional<ProtoChunk>
decodeProtoChunkNbt(std::span<const std::uint8_t> nbtBytes, int minY, int height,
                    std::string &error) {
  terrain::DecodeOptions opts;
  opts.requireFullStatus = false;
  opts.retainRawBlockEntities = true;
  // 世界生成与在线读取可遇到已注册但尚未实现运行期模拟的 26.1 方块状态；
  // 未注册名称或损坏调色板仍由 decodeChunkNbt 拒绝。
  opts.allowUnimplementedBlocks = true;
  const terrain::DecodedChunk decoded = terrain::decodeChunkNbt(nbtBytes, opts);
  return decodeProtoChunkFromDecoded(decoded, minY, height, error);
}

LifecycleLoadedChunk promoteProtoChunkToLoaded(
    std::shared_ptr<ProtoChunk> chunk, std::uint64_t epoch) {
  ProtoChunk &source = *chunk;
  LifecycleLoadedChunk out;
  out.position = source.pos();
  out.epoch = epoch;
  out.chunkX = source.pos().x;
  out.chunkZ = source.pos().z;
  out.statusName = "minecraft:full";
  out.isLightOn = source.isLightCorrect();
  // 世界生成产出的区块：管理器据此把它纳入受管持久化并重新调度后处理流体刻。
  out.generated = true;
  out.entityData = EntityChunkDataResult{
      EntityChunkDataResult::Status::Empty, {}};
  out.postProcessingPositions.reserve(source.postProcessing().size());
  const int minSectionY = source.minSectionY();
  for (std::size_t section = 0; section < source.postProcessing().size();
       ++section) {
    const int sectionY = minSectionY + static_cast<int>(section);
    for (std::int16_t packed : source.postProcessing()[section]) {
      out.postProcessingPositions.push_back(ProtoChunk::unpackOffsetCoordinates(
          packed, source.pos(), sectionY));
    }
  }
  auto &base = static_cast<tuff::BaseChunk &>(source);
  if (source.isLightCorrect()) {
    // 带持久化光照的原型（例如磁盘恢复后继续生成）：保留 terrain 视图，
    // 让安装路径按 isLightOn 还原光照层。
    out.sections.reserve(source.sections().size());
    for (ProtoChunkSection &sec : source.sections()) {
      // 所有区段都保留：生成区块的 NBT 模板包含全部区段，管理器的可写区段集合
      // 必须与之一致，否则在空区段放置方块会被错误地标记为“模板缺失”。
      terrain::Section dst;
      dst.y = sec.sectionY();
      if (!isUniformOrdinaryAirSection(sec))
        dst.blockStates = packSectionBlocks(sec);
      terrain::PackedBiomes packedBiomes;
      source.biomes(static_cast<int>(&sec - source.sections().data()),
                    source.defaultBiome())
          .pack(packedBiomes.palette, packedBiomes.data,
                packedBiomes.bitsPerEntry);
      dst.biomes = std::move(packedBiomes);
      dst.blockLight = sec.blockLight.take();
      dst.skyLight = sec.skyLight.take();
      out.sections.push_back(std::move(dst));
    }
  } else {
    // 零拷贝晋升：区段“共享”底层 `SectionStorage`，不再 pack 成 terrain::Section
    // 再重建一遍。之所以是共享而不是搬走：光照引擎可能仍持有这个 ProtoChunk 的
    // `shared_ptr` 并直接读它的区段，安装后由 adoptDirectGeometry 换成 World 直读，
    // 那之后原型才会被释放。
    out.prebuiltSectionCount = source.sectionCount();
    out.prebuiltMinSectionY = source.minSectionY();
    out.prebuiltSections.emplace();
    out.prebuiltBiomes.emplace();
    for (int i = 0; i < source.sectionCount(); ++i) {
      const std::size_t index = static_cast<std::size_t>(i);
      (*out.prebuiltSections)[index] = base.sections[index].share();
      (*out.prebuiltBiomes)[index] = base.biomeSections[index];
    }
  }
  out.blockTicks = std::move(source.blockTicks());
  out.fluidTicks = std::move(source.fluidTicks());
  out.movingPistons = std::move(source.movingPistons());
  out.blockEntities = std::move(source.pendingBlockEntities());
  out.entities = std::move(source.entities());
  return out;
}

nbt::RootTag encodeDirectChunkToNbtImpl(const DirectChunkTerrainSnapshot &snap) {
  nbt::RootTag root{"", nbt::Tag::makeCompound()};
  addCompoundField(root.value, "DataVersion", makeIntTag(4786));
  addCompoundField(root.value, "xPos", makeIntTag(snap.position.x));
  addCompoundField(root.value, "yPos", makeIntTag(snap.minSectionY));
  addCompoundField(root.value, "zPos", makeIntTag(snap.position.z));
  addCompoundField(root.value, "LastUpdate", makeLongTag(snap.lastUpdate));
  addCompoundField(root.value, "InhabitedTime", makeLongTag(snap.inhabitedTime));
  addCompoundField(root.value, "Status", makeStringTag("minecraft:full"));

  const int secCount = snap.sectionCount;
  nbt::Tag sectionsTag = nbt::Tag::makeList(10);
  sectionsTag.asList().reserve(static_cast<std::size_t>(secCount));
  const BlockPalettedContainer emptyBlocks;
  const BiomePalettedContainer defaultBiomes(kDefaultBiomeId);
  for (int i = 0; i < secCount; ++i) {
    const std::size_t idx = static_cast<std::size_t>(i);
    nbt::Tag secTag = nbt::Tag::makeCompound();
    addCompoundField(
        secTag, "Y",
        makeByteTag(static_cast<std::int8_t>(snap.minSectionY + i)));
    const BlockPalettedContainer &blocks =
        idx < snap.blockSections.size() ? snap.blockSections[idx] : emptyBlocks;
    const BiomePalettedContainer &biomes =
        idx < snap.biomeSections.size() ? snap.biomeSections[idx] : defaultBiomes;
    addCompoundField(secTag, "block_states",
                     makeBlockStatesTag(packBlockContainer(blocks)));
    addCompoundField(secTag, "biomes", makeBiomesTagFromStorage(biomes));
    sectionsTag.asList().push_back(std::move(secTag));
  }
  addCompoundField(root.value, "sections", std::move(sectionsTag));

  addCompoundField(root.value, "block_entities", nbt::Tag::makeList(0));
  addCompoundField(root.value, "block_ticks", nbt::Tag::makeList(0));
  addCompoundField(root.value, "fluid_ticks", nbt::Tag::makeList(0));

  nbt::Tag postProcTag = nbt::Tag::makeList(9);
  auto &postProcList = postProcTag.asList();
  postProcList.reserve(static_cast<std::size_t>(secCount));
  for (int i = 0; i < secCount; ++i)
    postProcList.push_back(nbt::Tag::makeList(0));
  addCompoundField(root.value, "PostProcessing", std::move(postProcTag));

  nbt::Tag hmTag = nbt::Tag::makeCompound();
  for (const auto &[key, words] : snap.heightmaps) {
    std::vector<std::int64_t> longs;
    longs.reserve(words.size());
    for (std::uint64_t w : words)
      longs.push_back(static_cast<std::int64_t>(w));
    addCompoundField(hmTag, key, nbt::Tag::makeLongArray(std::move(longs)));
  }
  addCompoundField(root.value, "Heightmaps", std::move(hmTag));

  if (snap.structuresTag.has_value()) {
    addCompoundField(root.value, "structures", *snap.structuresTag);
  } else {
    addCompoundField(root.value, "structures",
                     encodeChunkStructureDataTag(nullptr, nullptr));
  }
  return root;
}

} // namespace tuff::worldgen

namespace tuff {

nbt::RootTag encodeDirectChunkToNbt(const DirectChunkTerrainSnapshot &snapshot) {
  return worldgen::encodeDirectChunkToNbtImpl(snapshot);
}

} // namespace tuff
