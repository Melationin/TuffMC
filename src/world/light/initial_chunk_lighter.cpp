#include "tuff/world/light/initial_chunk_lighter.hpp"

#include "world/light/common.hpp"
#include "world/light/spsc_ring.hpp"
#include "tuff/world/levelgen/proto_chunk.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <memory>
#include <shared_mutex>
#include <vector>

namespace tuff {
namespace {

using light_internal::emptyLightProperties;
using light_internal::emptyShape;
using light_internal::hasLightFaceRect;
using light_internal::lightOpacity;
using light_internal::sectionViewOfLiveChunk;
using light_internal::TaskQueue;
using worldgen::ProtoChunk;
using worldgen::ProtoChunkLightSummary;

constexpr std::array<int, 6> kDirDx{{0, 0, 0, 0, -1, 1}};
constexpr std::array<int, 6> kDirDy{{-1, 1, 0, 0, 0, 0}};
constexpr std::array<int, 6> kDirDz{{0, 0, -1, 1, 0, 0}};

bool isSourceEdgeOccluded(const BlockLightProperties &top,
                          const BlockLightProperties &bottom) noexcept {
  if (bottom.supported && bottom.dampening != 0)
    return true;
  return lightFaceShapesOcclude(top, bottom, LightDirection::Down);
}

void captureChunkViews(const BaseChunk &chunk, LightSectionView *outViews,
                       int minSecY, int secCount) {
  std::shared_lock<std::shared_mutex> lock;
  if (chunk.resizeMutex != nullptr)
    lock = std::shared_lock<std::shared_mutex>(*chunk.resizeMutex);
  for (int i = 0; i < secCount; ++i)
    outViews[i] = sectionViewOfLiveChunk(chunk, minSecY + i, minSecY, secCount);
}

std::shared_ptr<const ProtoChunkLightSummary>
buildSummaryFromViews(const LightSectionView *views, int minSecY, int secCount,
                      const LightOpticalTable &optical, bool skyLightEnabled,
                      std::uint64_t mutationSeq = 0) {
  auto summary = std::make_shared<ProtoChunkLightSummary>();
  summary->skyLightEnabled = skyLightEnabled;
  summary->mutationSeq = mutationSeq;
  const int minY = minSecY * 16;
  const int sentinel = minY - 1;

  for (int s = 0; s < secCount; ++s) {
    const LightSectionView &v = views[s];
    if (!v.empty && s < 64)
      summary->nonEmptySectionMask |= (std::uint64_t{1} << s);
    const int baseY = (minSecY + s) * 16;
    if (v.bits == 0) {
      const auto &props = optical[optical.classForState(v.single)].properties;
      if (!props.supported) {
        summary->unsupportedCells += static_cast<std::uint32_t>(kLightVolume);
      } else if (props.emission > 0) {
        summary->emissiveBlocks.reserve(summary->emissiveBlocks.size() +
                                        kLightVolume);
        for (int idx = 0; idx < kLightVolume; ++idx) {
          summary->emissiveBlocks.push_back(
              {static_cast<std::uint16_t>(idx),
               static_cast<std::int16_t>(baseY + (idx >> 8)), props.emission});
        }
      }
      continue;
    }

    bool anyEmission = v.isDirect();
    bool anyUnsupported = v.isDirect();
    const std::size_t palCount = std::min<std::size_t>(v.palette.size(), 256);
    std::array<const BlockLightProperties *, 256> palProps{};
    for (std::size_t pi = 0; pi < v.palette.size(); ++pi) {
      const auto &props =
          optical[optical.classForState(v.palette[pi])].properties;
      if (pi < 256)
        palProps[pi] = &props;
      if (!props.supported)
        anyUnsupported = true;
      else if (props.emission > 0)
        anyEmission = true;
    }
    if (!anyEmission && !anyUnsupported)
      continue;

    if (v.bits == 8 && std::endian::native == std::endian::little &&
        v.packedWords.size() >= 512) [[likely]] {
      const auto *bytes =
          reinterpret_cast<const std::uint8_t *>(v.packedWords.data());
      for (int idx = 0; idx < kLightVolume; ++idx) {
        const std::uint16_t pIdx = bytes[idx];
        const auto &props =
            pIdx < palCount
                ? *palProps[pIdx]
                : optical[optical.classForState(
                              v.atomicStateAt(static_cast<std::size_t>(idx)))]
                      .properties;
        if (!props.supported) {
          ++summary->unsupportedCells;
        } else if (props.emission > 0) {
          summary->emissiveBlocks.push_back(
              {static_cast<std::uint16_t>(idx),
               static_cast<std::int16_t>(baseY + (idx >> 8)), props.emission});
        }
      }
    } else {
      for (int idx = 0; idx < kLightVolume; ++idx) {
        const std::uint16_t pIdx =
            v.atomicPaletteIndexAt(static_cast<std::size_t>(idx));
        const auto &props =
            pIdx < palCount
                ? *palProps[pIdx]
                : optical[optical.classForState(
                              v.atomicStateAt(static_cast<std::size_t>(idx)))]
                      .properties;
        if (!props.supported) {
          ++summary->unsupportedCells;
        } else if (props.emission > 0) {
          summary->emissiveBlocks.push_back(
              {static_cast<std::uint16_t>(idx),
               static_cast<std::int16_t>(baseY + (idx >> 8)), props.emission});
        }
      }
    }
  }

  if (!skyLightEnabled) {
    summary->skySources.fill(sentinel);
    summary->minSkySourceY = sentinel;
    summary->maxSkySourceY = sentinel;
    return summary;
  }

  const auto &empty = emptyLightProperties();
  summary->skySources.fill(sentinel);
  std::array<const BlockLightProperties *, 256> tops;
  tops.fill(&empty);
  std::array<bool, 256> done{};
  int remainingOpen = 256;
  int nonEmptyTopCount = 0;

  for (int s = secCount - 1; s >= 0 && remainingOpen > 0; --s) {
    const LightSectionView &v = views[s];
    const int baseY = (minSecY + s) * 16;
    if (v.bits == 0) {
      const auto &props = optical[optical.classForState(v.single)].properties;
      const bool uniformEmpty =
          v.empty && props.supported && props.dampening == 0 &&
          !hasLightFaceRect(props, 0) && !hasLightFaceRect(props, 1);
      if (uniformEmpty) {
        if (nonEmptyTopCount == 0)
          continue;
        for (int col = 0; col < 256; ++col) {
          if (done[col])
            continue;
          if (tops[col] != &empty) {
            if (isSourceEdgeOccluded(*tops[col], empty)) {
              summary->skySources[col] = baseY + 16;
              done[col] = true;
              --remainingOpen;
            } else {
              tops[col] = &empty;
            }
            --nonEmptyTopCount;
          }
        }
        continue;
      }
      const bool selfOccludes = isSourceEdgeOccluded(props, props);
      for (int col = 0; col < 256; ++col) {
        if (done[col])
          continue;
        if (isSourceEdgeOccluded(*tops[col], props)) {
          summary->skySources[col] = baseY + 16;
          done[col] = true;
          --remainingOpen;
          if (tops[col] != &empty)
            --nonEmptyTopCount;
        } else if (selfOccludes) {
          summary->skySources[col] = baseY + 15;
          done[col] = true;
          --remainingOpen;
          if (tops[col] != &empty)
            --nonEmptyTopCount;
        } else {
          if (tops[col] == &empty)
            ++nonEmptyTopCount;
          tops[col] = &props;
        }
      }
      continue;
    }

    if (v.empty && !v.isDirect()) {
      bool allUniformEmpty = true;
      for (BlockState::Id sid : v.palette) {
        const auto &props = optical[optical.classForState(sid)].properties;
        if (!props.supported || props.dampening != 0 ||
            hasLightFaceRect(props, 0) || hasLightFaceRect(props, 1)) {
          allUniformEmpty = false;
          break;
        }
      }
      if (allUniformEmpty) {
        if (nonEmptyTopCount == 0)
          continue;
        for (int col = 0; col < 256; ++col) {
          if (done[col])
            continue;
          if (tops[col] != &empty) {
            if (isSourceEdgeOccluded(*tops[col], empty)) {
              summary->skySources[col] = baseY + 16;
              done[col] = true;
              --remainingOpen;
            } else {
              tops[col] = &empty;
            }
            --nonEmptyTopCount;
          }
        }
        continue;
      }
    }

    const std::size_t palCount = std::min<std::size_t>(v.palette.size(), 256);
    std::array<const BlockLightProperties *, 256> palProps{};
    std::array<std::uint8_t, 256> palFastKind{}; // 1: air-like, 2: occludes empty
    for (std::size_t pi = 0; pi < palCount; ++pi) {
      const auto &props =
          optical[optical.classForState(v.palette[pi])].properties;
      palProps[pi] = &props;
      if (props.supported && props.dampening == 0 &&
          !hasLightFaceRect(props, 0) && !hasLightFaceRect(props, 1)) {
        palFastKind[pi] = 1;
      } else if (isSourceEdgeOccluded(empty, props)) {
        palFastKind[pi] = 2;
      }
    }

    const bool fast8 =
        (v.bits == 8) && (std::endian::native == std::endian::little) &&
        (v.packedWords.size() >= 512);
    const auto *bytes8 =
        fast8 ? reinterpret_cast<const std::uint8_t *>(v.packedWords.data())
              : nullptr;

    for (int localY = 15; localY >= 0 && remainingOpen > 0; --localY) {
      const std::size_t planeBase = static_cast<std::size_t>(localY) << 8;
      const int edgeResultY = baseY + localY + 1;
      for (int col = 0; col < 256; ++col) {
        if (done[col])
          continue;
        const std::size_t cell = planeBase + static_cast<std::size_t>(col);
        const std::uint16_t pIdx =
            fast8 ? static_cast<std::uint16_t>(bytes8[cell])
                  : v.atomicPaletteIndexAt(cell);
        if (pIdx < palCount && tops[col] == &empty) [[likely]] {
          const std::uint8_t fk = palFastKind[pIdx];
          if (fk == 1)
            continue;
          if (fk == 2) {
            summary->skySources[col] = edgeResultY;
            done[col] = true;
            --remainingOpen;
            continue;
          }
        }
        const auto &bottom =
            pIdx < palCount
                ? *palProps[pIdx]
                : optical[optical.classForState(v.atomicStateAt(cell))]
                      .properties;
        if (isSourceEdgeOccluded(*tops[col], bottom)) {
          summary->skySources[col] = edgeResultY;
          done[col] = true;
          --remainingOpen;
          if (tops[col] != &empty)
            --nonEmptyTopCount;
        } else {
          if (tops[col] == &empty)
            ++nonEmptyTopCount;
          tops[col] = &bottom;
        }
      }
    }
  }

  int minSource = summary->skySources[0];
  int maxSource = summary->skySources[0];
  for (int col = 1; col < 256; ++col) {
    minSource = std::min(minSource, summary->skySources[col]);
    maxSource = std::max(maxSource, summary->skySources[col]);
  }
  summary->minSkySourceY = minSource;
  summary->maxSkySourceY = maxSource;
  return summary;
}

// 64-bit packed BFS task:
//   [0..5]   gx (0..47)
//   [6..11]  gz (0..47)
//   [12..23] gy (0..lightHeight-1)
//   [24..27] level (0..15)
//   [28..33] directions (6 bits)
//   [34]     fromEmpty
//   [35]     fromEmission
inline std::uint64_t packTask(int gx, int gz, int gy, std::uint8_t level,
                              std::uint8_t dirs, bool fromEmpty,
                              bool fromEmission) noexcept {
  return static_cast<std::uint64_t>(gx & 63) |
         (static_cast<std::uint64_t>(gz & 63) << 6) |
         (static_cast<std::uint64_t>(gy & 4095) << 12) |
         (static_cast<std::uint64_t>(level & 15) << 24) |
         (static_cast<std::uint64_t>(dirs & 63) << 28) |
         (static_cast<std::uint64_t>(fromEmpty ? 1 : 0) << 34) |
         (static_cast<std::uint64_t>(fromEmission ? 1 : 0) << 35);
}

inline int taskGx(std::uint64_t t) noexcept { return static_cast<int>(t & 63); }
inline int taskGz(std::uint64_t t) noexcept {
  return static_cast<int>((t >> 6) & 63);
}
inline int taskGy(std::uint64_t t) noexcept {
  return static_cast<int>((t >> 12) & 4095);
}
inline int taskLevel(std::uint64_t t) noexcept {
  return static_cast<int>((t >> 24) & 15);
}
inline std::uint8_t taskDirs(std::uint64_t t) noexcept {
  return static_cast<std::uint8_t>((t >> 28) & 63);
}
inline bool taskFromEmpty(std::uint64_t t) noexcept {
  return ((t >> 34) & 1) != 0;
}
inline bool taskFromEmission(std::uint64_t t) noexcept {
  return ((t >> 35) & 1) != 0;
}
inline std::uint32_t taskSectionKey(std::uint64_t t) noexcept {
  return static_cast<std::uint32_t>(((taskGx(t) >> 4) << 16) |
                                    ((taskGz(t) >> 4) << 12) |
                                    (taskGy(t) >> 4));
}

inline int distCenterXZ(int gx, int gz) noexcept {
  const int dx = gx < 16 ? (16 - gx) : (gx > 31 ? (gx - 31) : 0);
  const int dz = gz < 16 ? (16 - gz) : (gz > 31 ? (gz - 31) : 0);
  return dx + dz;
}

constexpr std::array<std::ptrdiff_t, 6> kCellDelta{{-256, 256, -16, 16, -1, 1}};

// Packed bit-position deltas for (gx | (gz << 6) | (gy << 12)) valid whenever
// the source voxel is strictly interior to its section (lx, ly, lz in [1..14]),
// guaranteeing zero borrow/carry across bitfields.
constexpr std::array<std::uint64_t, 6> kTaskPosDelta{{
    static_cast<std::uint64_t>(-4096LL), // dir 0: dy = -1
    4096ULL,                             // dir 1: dy = +1
    static_cast<std::uint64_t>(-64LL),   // dir 2: dz = -1
    64ULL,                               // dir 3: dz = +1
    static_cast<std::uint64_t>(-1LL),    // dir 4: dx = -1
    1ULL,                                // dir 5: dx = +1
}};

// Pre-shifted outgoing direction masks (63 & ~(1 << (dir ^ 1))) << 28.
constexpr std::array<std::uint64_t, 6> kTaskOutDirsShifted{{
    static_cast<std::uint64_t>(63u & ~(1u << 1)) << 28,
    static_cast<std::uint64_t>(63u & ~(1u << 0)) << 28,
    static_cast<std::uint64_t>(63u & ~(1u << 3)) << 28,
    static_cast<std::uint64_t>(63u & ~(1u << 2)) << 28,
    static_cast<std::uint64_t>(63u & ~(1u << 5)) << 28,
    static_cast<std::uint64_t>(63u & ~(1u << 4)) << 28,
}};

// Exact distCenterXZ(nx, nz) - distCenterXZ(gx, gz) for interior voxels
// (lx, lz in [1..14]) of each chunk ci = cz * 3 + cx in the 3x3 grid.
constexpr std::array<std::array<std::int8_t, 6>, 9> kInteriorDistDelta{{
    {{0, 0, 1, -1, 1, -1}},   // ci=0: cx=0, cz=0
    {{0, 0, 1, -1, 0, 0}},    // ci=1: cx=1, cz=0
    {{0, 0, 1, -1, -1, 1}},   // ci=2: cx=2, cz=0
    {{0, 0, 0, 0, 1, -1}},    // ci=3: cx=0, cz=1
    {{0, 0, 0, 0, 0, 0}},     // ci=4: cx=1, cz=1 (center chunk)
    {{0, 0, 0, 0, -1, 1}},    // ci=5: cx=2, cz=1
    {{0, 0, -1, 1, 1, -1}},   // ci=6: cx=0, cz=2
    {{0, 0, -1, 1, 0, 0}},    // ci=7: cx=1, cz=2
    {{0, 0, -1, 1, -1, 1}},   // ci=8: cx=2, cz=2
}};

struct CompactOptical {
  std::uint8_t opacity = 1; // 1..15 if supported, 16 if !supported
  // bit 7 (0x80): emptyShape; bits 0..6: occlusionShapeId (0..53), or 0x7F if !supported
  std::uint8_t shape = 0x80u;
};

inline constexpr CompactOptical kEmptyCompact{1u, 0x80u};
inline constexpr CompactOptical kUnsupportedCompact{16u, 0xFFu};

inline CompactOptical
makeCompactOptical(const BlockLightProperties &p) noexcept {
  if (!p.supported)
    return kUnsupportedCompact;
  const std::uint8_t op = p.dampening > 1 ? p.dampening : 1u;
  const std::uint8_t sh =
      p.occlusionShapeId < detail::kLightOcclusionShapeTableSize
          ? p.occlusionShapeId
          : 0u;
  const std::uint8_t emp =
      (!p.canOcclude || !p.useShapeForLightOcclusion) ? 0x80u : 0u;
  return CompactOptical{op, static_cast<std::uint8_t>(sh | emp)};
}

inline bool compactFaceOccludes(std::uint8_t fromShape, std::uint8_t toShape,
                                int dir) noexcept {
  if ((fromShape | toShape) == 0u) [[likely]]
    return false;
  if (fromShape == 0x7Fu || toShape == 0x7Fu) [[unlikely]]
    return true;
  return (detail::kLightFaceOcclusionTable[fromShape][toShape] &
          (1u << dir)) != 0u;
}

struct InitialLightScratch {
  static constexpr int kMaxLightSections = kSectionCapacity + 2;

  struct SectionSlot {
    std::int8_t state = -2; // -2: Missing, -1: Mixed, 0..15: Uniform
    std::uint8_t *data = nullptr;
  };

  struct FastSectionProps {
    const std::uint8_t *byteCells = nullptr;
    std::uint32_t palOffset = 0;
    std::uint16_t palCount = 0;
    CompactOptical singleOpt{};
    std::uint8_t kind = 0; // 0: unbuilt, 1: single, 2: bits==8 direct, 3: general packed
  };

  std::array<std::array<SectionSlot, kMaxLightSections>, 9> grid{};
  std::array<std::array<int, kMaxLightSections>, 9> inherited{};
  std::array<std::uint64_t, 9> eligibleMask{};
  std::array<std::array<FastSectionProps, kSectionCapacity>, 9> fastProps{};
  std::vector<CompactOptical> palCompactArena;
  std::vector<std::unique_ptr<std::array<std::uint8_t, kLightVolume>>> slabs;
  std::size_t nextFreeSlab = 0;

  TaskQueue<std::uint64_t> mainQueue;
  TaskQueue<std::uint64_t> currentQueue;

  void resetFastProps(int secCount) {
    palCompactArena.clear();
    if (palCompactArena.capacity() < 4096)
      palCompactArena.reserve(4096);
    for (int ci = 0; ci < 9; ++ci) {
      for (int s = 0; s < secCount; ++s)
        fastProps[ci][static_cast<std::size_t>(s)].kind = 0;
    }
  }

  std::uint8_t *acquireSlab(std::uint8_t fillByte) {
    if (nextFreeSlab >= slabs.size())
      slabs.push_back(std::make_unique<std::array<std::uint8_t, kLightVolume>>());
    std::uint8_t *ptr = slabs[nextFreeSlab++]->data();
    std::memset(ptr, fillByte, kLightVolume);
    return ptr;
  }

  void resetGrid(int lightSecCount) {
    nextFreeSlab = 0;
    for (int ci = 0; ci < 9; ++ci) {
      for (int sy = 0; sy < lightSecCount; ++sy)
        grid[ci][sy] = {-2, nullptr};
    }
    mainQueue.clear();
    currentQueue.clear();
  }
};

struct InitialLightContext {
  InitialLightScratch &sc;
  const std::array<const BaseChunk *, 9> &chunks3x3;
  const std::array<std::array<LightSectionView, kSectionCapacity>, 9> &blockGrid;
  const std::array<std::shared_ptr<const ProtoChunkLightSummary>, 9> &summaries;
  const LightOpticalTable &optical;
  int minSecY = 0;
  int secCount = 0;
  int lightSecCount = 0;
  int minY = 0;
  int sentinel = 0;
  int lightBottom = 0;
  int lightTop = 0;
  int lightHeight = 0;

  bool isEligible(int ci, int sy) const noexcept {
    return ((sc.eligibleMask[ci] >> sy) & 1u) != 0;
  }

  InitialLightScratch::FastSectionProps &ensureFastProps(int ci,
                                                         int secIdx) noexcept {
    auto &fp = sc.fastProps[ci][static_cast<std::size_t>(secIdx)];
    if (fp.kind == 0) [[unlikely]] {
      const LightSectionView &v =
          blockGrid[ci][static_cast<std::size_t>(secIdx)];
      if (v.bits == 0) {
        fp.singleOpt =
            makeCompactOptical(optical[optical.classForState(v.single)].properties);
        fp.byteCells = nullptr;
        fp.palOffset = 0;
        fp.palCount = 0;
        fp.kind = 1;
      } else {
        fp.palOffset = static_cast<std::uint32_t>(sc.palCompactArena.size());
        const std::size_t n = std::min<std::size_t>(v.palette.size(), 65535);
        fp.palCount = static_cast<std::uint16_t>(n);
        if (sc.palCompactArena.size() + n > sc.palCompactArena.capacity())
          sc.palCompactArena.reserve((sc.palCompactArena.size() + n) * 2);
        for (std::size_t pi = 0; pi < n; ++pi) {
          sc.palCompactArena.push_back(makeCompactOptical(
              optical[optical.classForState(v.palette[pi])].properties));
        }
        if (v.bits == 8 && std::endian::native == std::endian::little &&
            v.packedWords.size() >= 512) {
          fp.byteCells =
              reinterpret_cast<const std::uint8_t *>(v.packedWords.data());
          fp.kind = 2;
        } else {
          fp.byteCells = nullptr;
          fp.kind = 3;
        }
      }
    }
    return fp;
  }

  CompactOptical compactAt(int ci, int gx, int gy, int gz) noexcept {
    const int secIdx = (gy >> 4) - 1;
    if (static_cast<unsigned>(secIdx) >= static_cast<unsigned>(secCount))
      return kEmptyCompact;
    if (!chunks3x3[ci])
      return kUnsupportedCompact;
    const auto &fp = ensureFastProps(ci, secIdx);
    if (fp.kind == 1)
      return fp.singleOpt;
    const std::size_t cell = lightIndex(gx, gy, gz);
    if (fp.kind == 2) [[likely]] {
      const std::uint16_t pIdx = fp.byteCells[cell];
      if (pIdx < fp.palCount) [[likely]]
        return sc.palCompactArena[fp.palOffset + pIdx];
    } else {
      const LightSectionView &v =
          blockGrid[ci][static_cast<std::size_t>(secIdx)];
      const std::uint16_t pIdx = v.atomicPaletteIndexAt(cell);
      if (pIdx < fp.palCount) [[likely]]
        return sc.palCompactArena[fp.palOffset + pIdx];
    }
    const LightSectionView &v = blockGrid[ci][static_cast<std::size_t>(secIdx)];
    return makeCompactOptical(
        optical[optical.classForState(v.atomicStateAt(cell))].properties);
  }

  int getBlockLevel(int ci, int gx, int gy, int gz) const noexcept {
    const auto &slot = sc.grid[ci][gy >> 4];
    if (slot.state == -1)
      return slot.data[lightIndex(gx, gy, gz)];
    return slot.state >= 0 ? slot.state : 0;
  }

  bool setBlockLevel(int ci, int gx, int gy, int gz, int level) {
    auto &slot = sc.grid[ci][gy >> 4];
    if (slot.state == -2) {
      if (level == 0)
        return false;
      slot.data = sc.acquireSlab(0);
      slot.state = -1;
    } else if (slot.state >= 0) {
      if (slot.state == level)
        return false;
      slot.data = sc.acquireSlab(static_cast<std::uint8_t>(slot.state));
      slot.state = -1;
    }
    const std::size_t idx = lightIndex(gx, gy, gz);
    if (slot.data[idx] == level)
      return false;
    slot.data[idx] = static_cast<std::uint8_t>(level);
    return true;
  }

  int getSkyLevel(int ci, int gx, int gy, int gz) const noexcept {
    const int sy = gy >> 4;
    const auto &slot = sc.grid[ci][sy];
    if (slot.state == -1)
      return slot.data[lightIndex(gx, gy, gz)];
    if (slot.state >= 0)
      return slot.state;
    const int baseSy = sc.inherited[ci][sy];
    if (baseSy < 0)
      return 15;
    const auto &aboveSlot = sc.grid[ci][baseSy];
    if (aboveSlot.state >= 0)
      return aboveSlot.state;
    if (aboveSlot.state == -1)
      return aboveSlot.data[lightIndex(gx, 0, gz)];
    return 15;
  }

  bool setSkyLevel(int ci, int gx, int gy, int gz, int level) {
    const int sy = gy >> 4;
    if (!isEligible(ci, sy))
      return false;
    auto &slot = sc.grid[ci][sy];
    if (slot.state >= 0) {
      if (slot.state == level)
        return false;
      slot.data = sc.acquireSlab(static_cast<std::uint8_t>(slot.state));
      slot.state = -1;
    } else if (slot.state == -2) {
      return false;
    }
    const std::size_t idx = lightIndex(gx, gy, gz);
    if (slot.data[idx] == level)
      return false;
    slot.data[idx] = static_cast<std::uint8_t>(level);
    return true;
  }

  int countEmptySectionsBelowIfAtBorder(int ci, int gx, int gz,
                                        int gy) const noexcept {
    if ((gy & 15) != 0)
      return 0;
    const int lx = gx & 15;
    const int lz = gz & 15;
    if (lx != 0 && lx != 15 && lz != 0 && lz != 15)
      return 0;
    const int sy = gy >> 4;
    int count = 0;
    for (int below = sy - 1; below >= 0; --below) {
      if (isEligible(ci, below))
        break;
      ++count;
    }
    return count;
  }

  int sourceAt(int gx, int gz) const noexcept {
    if (static_cast<unsigned>(gx) >= 48u || static_cast<unsigned>(gz) >= 48u)
      return sentinel;
    const int ci = (gz >> 4) * 3 + (gx >> 4);
    if (!summaries[ci])
      return sentinel;
    return summaries[ci]->skySources[(gz & 15) * 16 + (gx & 15)];
  }
};

LightLayerSnapshot foldSectionSlot(const InitialLightScratch::SectionSlot &slot) {
  if (slot.state == -2)
    return LightLayerSnapshot::missing();
  if (slot.state >= 0)
    return LightLayerSnapshot::uniform(static_cast<std::uint8_t>(slot.state));
  const std::uint8_t *data = slot.data;
  const std::uint8_t first = data[0];
  const std::uint64_t fill64 =
      static_cast<std::uint64_t>(first) * 0x0101010101010101ULL;
  bool allEqual = true;
  for (std::size_t off = 0; off < kLightVolume; off += 8) {
    std::uint64_t w;
    std::memcpy(&w, data + off, sizeof(w));
    if (w != fill64) {
      allEqual = false;
      break;
    }
  }
  if (allEqual)
    return LightLayerSnapshot::uniform(first);
  std::array<std::uint8_t, kLightVolume> arr;
  std::memcpy(arr.data(), data, kLightVolume);
  return LightLayerSnapshot::mixed(arr);
}

bool crossedSkySectionEdge(int direction, int localX, int localZ) noexcept {
  if (direction == 2)
    return localZ == 15;
  if (direction == 3)
    return localZ == 0;
  if (direction == 4)
    return localX == 15;
  if (direction == 5)
    return localX == 0;
  return false;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void runBlockLightPass(InitialLightContext &ctx,
                       std::vector<LightLayerSnapshot> &outLayers) {
  InitialLightScratch &sc = ctx.sc;
  for (int ci = 0; ci < 9; ++ci) {
    if (!ctx.summaries[ci])
      continue;
    const int dx = (ci % 3) - 1;
    const int dz = (ci / 3) - 1;
    for (const auto &cell : ctx.summaries[ci]->emissiveBlocks) {
      const int lx = dx * 16 + static_cast<int>(cell.packedLocal & 15u);
      const int lz = dz * 16 + static_cast<int>((cell.packedLocal >> 4) & 15u);
      const int e = static_cast<int>(cell.emission);
      if (lx <= -e || lx >= 15 + e || lz <= -e || lz >= 15 + e)
        continue;
      const int gx = lx + 16;
      const int gz = lz + 16;
      if (distCenterXZ(gx, gz) >= e)
        continue;
      const int gy = static_cast<int>(cell.worldY) - ctx.lightBottom;
      const CompactOptical opt = ctx.compactAt(ci, gx, gy, gz);
      sc.mainQueue.push(packTask(gx, gz, gy, cell.emission, 63,
                                 (opt.shape & 0x80u) != 0u, true));
    }
  }

  if (!sc.mainQueue.empty()) {
    std::uint32_t activeSec = 0xFFFFFFFFu;
    int activeCi = 0;
    int activeSy = 0;
    InitialLightScratch::SectionSlot *activeSlot = nullptr;
    const LightSectionView *activeView = nullptr;
    const InitialLightScratch::FastSectionProps *activeFp = nullptr;
    std::uint8_t activeKind = 0;
    const std::uint8_t *activeBytes = nullptr;
    std::uint32_t activePalOffset = 0;
    std::uint16_t activePalCount = 0;
    CompactOptical activeSingleOpt = kEmptyCompact;
    const CompactOptical *activePal = nullptr;

    while (!sc.currentQueue.empty() || !sc.mainQueue.empty()) {
      std::uint64_t t;
      if (!sc.currentQueue.empty()) {
        t = sc.currentQueue.pop();
      } else {
        t = sc.mainQueue.pop();
        const std::uint32_t nextSec = taskSectionKey(t);
        if (nextSec != activeSec) {
          activeSec = nextSec;
          activeCi = (taskGz(t) >> 4) * 3 + (taskGx(t) >> 4);
          activeSy = taskGy(t) >> 4;
          activeSlot = &sc.grid[activeCi][activeSy];
          const int secIdx = activeSy - 1;
          if (static_cast<unsigned>(secIdx) <
                  static_cast<unsigned>(ctx.secCount) &&
              ctx.chunks3x3[activeCi]) {
            activeView =
                &ctx.blockGrid[activeCi][static_cast<std::size_t>(secIdx)];
            activeFp = &ctx.ensureFastProps(activeCi, secIdx);
            activeKind = activeFp->kind;
            activeBytes = activeFp->byteCells;
            activePalOffset = activeFp->palOffset;
            activePalCount = activeFp->palCount;
            activeSingleOpt = activeFp->singleOpt;
            activePal = activeKind >= 2
                            ? sc.palCompactArena.data() + activePalOffset
                            : nullptr;
          } else {
            activeView = nullptr;
            activeFp = nullptr;
            activeKind = 1;
            activeSingleOpt =
                static_cast<unsigned>(secIdx) >=
                        static_cast<unsigned>(ctx.secCount)
                    ? kEmptyCompact
                    : kUnsupportedCompact;
            activeBytes = nullptr;
            activePal = nullptr;
            activePalCount = 0;
          }
        }
      }

      const int gx = taskGx(t);
      const int gz = taskGz(t);
      const int gy = taskGy(t);
      const int targetLevel = taskLevel(t);
      const std::size_t fromCell = lightIndex(gx, gy, gz);
      int fromLevel = activeSlot->state == -1
                          ? static_cast<int>(activeSlot->data[fromCell])
                          : (activeSlot->state >= 0 ? activeSlot->state : 0);
      if (taskFromEmission(t) && fromLevel < targetLevel) {
        ctx.setBlockLevel(activeCi, gx, gy, gz, targetLevel);
        fromLevel = targetLevel;
      }
      if (fromLevel != targetLevel)
        continue;

      bool fromShapeReady = taskFromEmpty(t);
      std::uint8_t fromShape = 0;
      auto getFromShape = [&]() noexcept -> std::uint8_t {
        if (!fromShapeReady) {
          fromShapeReady = true;
          CompactOptical fOpt;
          if (activeKind == 2) {
            const std::uint16_t pIdx = activeBytes[fromCell];
            fOpt = pIdx < activePalCount
                       ? activePal[pIdx]
                       : makeCompactOptical(
                             ctx.optical[ctx.optical.classForState(
                                             activeView->atomicStateAt(fromCell))]
                                 .properties);
          } else if (activeKind == 1) {
            fOpt = activeSingleOpt;
          } else {
            fOpt = ctx.compactAt(activeCi, gx, gy, gz);
            if (activeKind >= 2)
              activePal = sc.palCompactArena.data() + activePalOffset;
          }
          fromShape = static_cast<std::uint8_t>(fOpt.shape & 0x7Fu);
        }
        return fromShape;
      };

      const int fromLevelMinus1 = fromLevel - 1;
      std::uint8_t dirs = taskDirs(t);
      while (dirs != 0) {
        const int dir = std::countr_zero(dirs);
        dirs &= static_cast<std::uint8_t>(dirs - 1);
        const int nx = gx + kDirDx[dir];
        const int ny = gy + kDirDy[dir];
        const int nz = gz + kDirDz[dir];
        if (static_cast<unsigned>(nx) >= 48u ||
            static_cast<unsigned>(nz) >= 48u ||
            static_cast<unsigned>(ny) >= static_cast<unsigned>(ctx.lightHeight))
          continue;
        const int dist = distCenterXZ(nx, nz);
        if (dist >= fromLevelMinus1)
          continue;

        const bool sameSection =
            (((nx ^ gx) | (ny ^ gy) | (nz ^ gz)) & ~15) == 0;
        if (sameSection) [[likely]] {
          const std::size_t nCell = static_cast<std::size_t>(
              static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
          const int toLevel =
              activeSlot->state == -1
                  ? static_cast<int>(activeSlot->data[nCell])
                  : (activeSlot->state >= 0 ? activeSlot->state : 0);
          if (fromLevelMinus1 <= toLevel)
            continue;
          CompactOptical toOpt;
          if (activeKind == 2) [[likely]] {
            const std::uint16_t pIdx = activeBytes[nCell];
            toOpt = pIdx < activePalCount
                        ? activePal[pIdx]
                        : makeCompactOptical(
                              ctx.optical[ctx.optical.classForState(
                                              activeView->atomicStateAt(nCell))]
                                  .properties);
          } else if (activeKind == 1) {
            toOpt = activeSingleOpt;
          } else {
            toOpt = ctx.compactAt(activeCi, nx, ny, nz);
            if (activeKind >= 2)
              activePal = sc.palCompactArena.data() + activePalOffset;
          }
          const int newLevel = fromLevel - static_cast<int>(toOpt.opacity);
          if (newLevel <= toLevel || newLevel <= dist)
            continue;
          const std::uint8_t toShape =
              static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
          if ((toShape != 0u || !fromShapeReady || fromShape != 0u) &&
              compactFaceOccludes(getFromShape(), toShape, dir))
            continue;
          if (activeSlot->state != -1) {
            activeSlot->data = sc.acquireSlab(
                activeSlot->state >= 0
                    ? static_cast<std::uint8_t>(activeSlot->state)
                    : 0u);
            activeSlot->state = -1;
          }
          activeSlot->data[nCell] = static_cast<std::uint8_t>(newLevel);
          if (newLevel > 1) {
            sc.currentQueue.push(packTask(
                nx, nz, ny, static_cast<std::uint8_t>(newLevel),
                static_cast<std::uint8_t>(63u & ~(1u << (dir ^ 1))),
                (toOpt.shape & 0x80u) != 0u, false));
          }
          continue;
        }

        const int nci = (nz >> 4) * 3 + (nx >> 4);
        if (!ctx.chunks3x3[nci])
          continue;
        const int toLevel = ctx.getBlockLevel(nci, nx, ny, nz);
        if (fromLevelMinus1 <= toLevel)
          continue;
        const CompactOptical toOpt = ctx.compactAt(nci, nx, ny, nz);
        if (activeKind >= 2)
          activePal = sc.palCompactArena.data() + activePalOffset;
        const int newLevel = fromLevel - static_cast<int>(toOpt.opacity);
        if (newLevel <= toLevel || newLevel <= dist)
          continue;
        const std::uint8_t toShape =
            static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
        if ((toShape != 0u || !fromShapeReady || fromShape != 0u) &&
            compactFaceOccludes(getFromShape(), toShape, dir))
          continue;
        ctx.setBlockLevel(nci, nx, ny, nz, newLevel);
        if (newLevel > 1) {
          sc.mainQueue.push(packTask(
              nx, nz, ny, static_cast<std::uint8_t>(newLevel),
              static_cast<std::uint8_t>(63u & ~(1u << (dir ^ 1))),
              (toOpt.shape & 0x80u) != 0u, false));
        }
      }
    }
  }

  outLayers.resize(static_cast<std::size_t>(ctx.lightSecCount));
  for (int sy = 0; sy < ctx.lightSecCount; ++sy)
    outLayers[static_cast<std::size_t>(sy)] = foldSectionSlot(sc.grid[4][sy]);
}

#if defined(__GNUC__) || defined(__clang__)
#define TUFF_LIGHT_NOINLINE __attribute__((noinline))
#else
#define TUFF_LIGHT_NOINLINE
#endif

struct ActiveSkySection {
  std::uint32_t secKey = 0xFFFFFFFFu;
  int ci = 0;
  int sy = 0;
  bool eligible = false;
  InitialLightScratch::SectionSlot *slot = nullptr;
  const LightSectionView *view = nullptr;
  std::uint8_t kind = 0;
  const std::uint8_t *bytes = nullptr;
  std::uint32_t palOffset = 0;
  std::uint16_t palCount = 0;
  CompactOptical singleOpt = kEmptyCompact;
  const CompactOptical *pal = nullptr;
};

TUFF_LIGHT_NOINLINE CompactOptical slowCompactAtViewCell(
    const InitialLightContext &ctx, const LightSectionView *view,
    std::size_t cell) noexcept {
  return makeCompactOptical(
      ctx.optical[ctx.optical.classForState(view->atomicStateAt(cell))]
          .properties);
}

TUFF_LIGHT_NOINLINE void loadActiveSkySection(InitialLightContext &ctx,
                                              std::uint64_t t,
                                              std::uint32_t nextSec,
                                              ActiveSkySection &act) noexcept {
  InitialLightScratch &sc = ctx.sc;
  act.secKey = nextSec;
  act.ci = (taskGz(t) >> 4) * 3 + (taskGx(t) >> 4);
  act.sy = taskGy(t) >> 4;
  act.eligible = ctx.isEligible(act.ci, act.sy);
  act.slot = &sc.grid[act.ci][act.sy];
  const int secIdx = act.sy - 1;
  if (static_cast<unsigned>(secIdx) < static_cast<unsigned>(ctx.secCount) &&
      ctx.chunks3x3[act.ci]) {
    act.view = &ctx.blockGrid[act.ci][static_cast<std::size_t>(secIdx)];
    const auto &fp = ctx.ensureFastProps(act.ci, secIdx);
    act.kind = fp.kind;
    act.bytes = fp.byteCells;
    act.palOffset = fp.palOffset;
    act.palCount = fp.palCount;
    act.singleOpt = fp.singleOpt;
    act.pal =
        act.kind >= 2 ? sc.palCompactArena.data() + act.palOffset : nullptr;
  } else {
    act.view = nullptr;
    act.kind = 1;
    act.singleOpt =
        static_cast<unsigned>(secIdx) >= static_cast<unsigned>(ctx.secCount)
            ? kEmptyCompact
            : kUnsupportedCompact;
    act.bytes = nullptr;
    act.pal = nullptr;
    act.palCount = 0;
  }
}

TUFF_LIGHT_NOINLINE void initSkyLightGrid(InitialLightContext &ctx) {
  InitialLightScratch &sc = ctx.sc;
  sc.resetGrid(ctx.lightSecCount);
  sc.eligibleMask.fill(0);
  for (int ci = 0; ci < 9; ++ci) {
    if (!ctx.chunks3x3[ci])
      continue;
    const int cx = ci % 3;
    const int cz = ci / 3;
    std::uint64_t combinedNonEmpty = 0;
    for (int ncz = std::max(0, cz - 1); ncz <= std::min(2, cz + 1); ++ncz) {
      for (int ncx = std::max(0, cx - 1); ncx <= std::min(2, cx + 1); ++ncx) {
        const int nci = ncz * 3 + ncx;
        if (ctx.summaries[nci])
          combinedNonEmpty |= ctx.summaries[nci]->nonEmptySectionMask;
      }
    }
    // Section sy is eligible iff any of blockIdx in {sy-2, sy-1, sy} is set in combinedNonEmpty.
    for (int sy = 0; sy < ctx.lightSecCount; ++sy) {
      bool eligible = false;
      for (int dy = -1; dy <= 1; ++dy) {
        const int blockIdx = (sy - 1) + dy;
        if (blockIdx >= 0 && blockIdx < ctx.secCount && blockIdx < 64 &&
            ((combinedNonEmpty >> blockIdx) & 1ull) != 0) {
          eligible = true;
          break;
        }
      }
      if (eligible)
        sc.eligibleMask[ci] |= (std::uint64_t{1} << sy);
    }
  }

  for (int ci = 0; ci < 9; ++ci) {
    int above = -1;
    for (int sy = ctx.lightSecCount - 1; sy >= 0; --sy) {
      sc.inherited[ci][sy] = above;
      if (ctx.isEligible(ci, sy))
        above = sy;
    }
    if (!ctx.summaries[ci])
      continue;
    const auto &sources = ctx.summaries[ci]->skySources;
    std::array<int, 256> litFrom{};
    int minLit = std::numeric_limits<int>::max();
    int maxLit = std::numeric_limits<int>::min();
    for (int col = 0; col < 256; ++col) {
      const int v =
          sources[col] == ctx.sentinel ? ctx.lightBottom : sources[col];
      litFrom[col] = v;
      minLit = std::min(minLit, v);
      maxLit = std::max(maxLit, v);
    }
    for (int sy = 0; sy < ctx.lightSecCount; ++sy) {
      if (!ctx.isEligible(ci, sy)) {
        sc.grid[ci][sy] = {-2, nullptr};
        continue;
      }
      const int baseY = (ctx.minSecY - 1 + sy) * 16;
      if (maxLit <= baseY) {
        sc.grid[ci][sy] = {15, nullptr};
      } else if (minLit >= baseY + 16) {
        sc.grid[ci][sy] = {0, nullptr};
      } else {
        std::uint8_t *slab = sc.acquireSlab(0);
        for (int localY = 0; localY < 16; ++localY) {
          const int wy = baseY + localY;
          const std::size_t rowOff = static_cast<std::size_t>(localY) << 8;
          for (int col = 0; col < 256; ++col)
            slab[rowOff + static_cast<std::size_t>(col)] =
                wy >= litFrom[col] ? 15 : 0;
        }
        sc.grid[ci][sy] = {-1, slab};
      }
    }
  }
}

TUFF_LIGHT_NOINLINE void seedSkyLightSources(InitialLightContext &ctx) {
  InitialLightScratch &sc = ctx.sc;
  // Directly relax level=15 sky source edges into neighbors, immediately pruning
  // opaque solid targets (opacity >= 15) without ever entering the BFS queue.
  for (int ci = 0; ci < 9; ++ci) {
    if (!ctx.summaries[ci])
      continue;
    const int baseGx = (ci % 3) * 16;
    const int baseGz = (ci / 3) * 16;
    const auto &colSources = ctx.summaries[ci]->skySources;
    for (int z = 0; z < 16; ++z) {
      const int gz = baseGz + z;
      const int dzCenter = gz < 16 ? (16 - gz) : (gz > 31 ? (gz - 31) : 0);
      if (dzCenter >= 15)
        continue;
      for (int x = 0; x < 16; ++x) {
        const int gx = baseGx + x;
        const int dxCenter = gx < 16 ? (16 - gx) : (gx > 31 ? (gx - 31) : 0);
        if (dxCenter + dzCenter >= 15)
          continue;
        const int source = colSources[z * 16 + x];
        const int north = ctx.sourceAt(gx, gz - 1);
        const int south = ctx.sourceAt(gx, gz + 1);
        const int west = ctx.sourceAt(gx - 1, gz);
        const int east = ctx.sourceAt(gx + 1, gz);
        const int neighborHighest = std::max({north, south, west, east});
        const int first = source == ctx.sentinel ? ctx.minY : source;
        const int topSeedY =
            std::min(ctx.lightTop - 1, std::max(source, neighborHighest - 1));
        const bool atColBorder = (x == 0 || x == 15 || z == 0 || z == 15);
        for (int y = topSeedY; y >= first; --y) {
          if (y != source && y >= neighborHighest)
            continue;
          std::uint8_t directions = 0;
          if (y == source)
            directions |= 1u << 0;
          if (y < north)
            directions |= 1u << 2;
          if (y < south)
            directions |= 1u << 3;
          if (y < west)
            directions |= 1u << 4;
          if (y < east)
            directions |= 1u << 5;
          if (directions == 0)
            continue;

          const int gy = y - ctx.lightBottom;
          const int emptySectionsBelow =
              (atColBorder && (gy & 15) == 0)
                  ? ctx.countEmptySectionsBelowIfAtBorder(ci, gx, gz, gy)
                  : 0;
          bool fromShapeReady = false;
          std::uint8_t fromShape = 0;
          while (directions != 0) {
            const int dir = std::countr_zero(directions);
            directions &= static_cast<std::uint8_t>(directions - 1);
            const int nx = gx + kDirDx[dir];
            const int ny = gy + kDirDy[dir];
            const int nz = gz + kDirDz[dir];
            if (static_cast<unsigned>(nx) >= 48u ||
                static_cast<unsigned>(nz) >= 48u ||
                static_cast<unsigned>(ny) >=
                    static_cast<unsigned>(ctx.lightHeight))
              continue;
            const int dist = distCenterXZ(nx, nz);
            if (dist >= 14)
              continue;
            const int nci = (nz >> 4) * 3 + (nx >> 4);
            if (!ctx.chunks3x3[nci])
              continue;
            const CompactOptical toOpt = ctx.compactAt(nci, nx, ny, nz);
            const int newLevel = 15 - static_cast<int>(toOpt.opacity);
            if (newLevel <= dist)
              continue;
            const int toLevel = ctx.getSkyLevel(nci, nx, ny, nz);
            if (newLevel <= toLevel)
              continue;
            if (!fromShapeReady) {
              fromShapeReady = true;
              fromShape = static_cast<std::uint8_t>(
                  ctx.compactAt(ci, gx, gy, gz).shape & 0x7Fu);
            }
            const std::uint8_t toShape =
                static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
            if (compactFaceOccludes(fromShape, toShape, dir))
              continue;
            if (!ctx.setSkyLevel(nci, nx, ny, nz, newLevel))
              continue;
            const std::uint8_t outDirs =
                static_cast<std::uint8_t>(63u & ~(1u << (dir ^ 1)));
            if (newLevel > 1) {
              sc.mainQueue.push(packTask(
                  nx, nz, ny, static_cast<std::uint8_t>(newLevel), outDirs,
                  (toOpt.shape & 0x80u) != 0u, false));
            }
            if (emptySectionsBelow > 0 &&
                crossedSkySectionEdge(dir, nx & 15, nz & 15)) {
              const int startSy = (ny >> 4) - 1;
              const int endSy = startSy - emptySectionsBelow + 1;
              for (int sy = startSy; sy >= endSy; --sy) {
                if (!ctx.isEligible(nci, sy))
                  continue;
                for (int ly = 15; ly >= 0; --ly) {
                  const int py = (sy << 4) | ly;
                  if (ctx.setSkyLevel(nci, nx, py, nz, newLevel) &&
                      newLevel > 1) {
                    sc.mainQueue.push(packTask(
                        nx, nz, py, static_cast<std::uint8_t>(newLevel),
                        outDirs, true, false));
                  }
                }
              }
            }
          }
        }
      }
    }
  }
}

TUFF_LIGHT_NOINLINE void relaxSkyBoundaryOrSlow(InitialLightContext &ctx,
                                                ActiveSkySection &act,
                                                std::uint64_t t, int gx, int gy,
                                                int gz, std::size_t fromCell,
                                                int fromLevel) {
  InitialLightScratch &sc = ctx.sc;
  const int emptySectionsBelow =
      ctx.countEmptySectionsBelowIfAtBorder(act.ci, gx, gz, gy);
  bool fromShapeReady = taskFromEmpty(t);
  std::uint8_t fromShape = 0;
  auto getFromShape = [&]() noexcept -> std::uint8_t {
    if (!fromShapeReady) {
      fromShapeReady = true;
      CompactOptical fOpt;
      if (act.kind == 2) {
        const std::uint16_t pIdx = act.bytes[fromCell];
        fOpt = pIdx < act.palCount
                   ? act.pal[pIdx]
                   : slowCompactAtViewCell(ctx, act.view, fromCell);
      } else if (act.kind == 1) {
        fOpt = act.singleOpt;
      } else {
        fOpt = ctx.compactAt(act.ci, gx, gy, gz);
        if (act.kind >= 2)
          act.pal = sc.palCompactArena.data() + act.palOffset;
      }
      fromShape = static_cast<std::uint8_t>(fOpt.shape & 0x7Fu);
    }
    return fromShape;
  };

  const int fromLevelMinus1 = fromLevel - 1;
  std::uint8_t dirs = taskDirs(t);
  while (dirs != 0) {
    const int dir = std::countr_zero(dirs);
    dirs &= static_cast<std::uint8_t>(dirs - 1);
    const int nx = gx + kDirDx[dir];
    const int ny = gy + kDirDy[dir];
    const int nz = gz + kDirDz[dir];
    if (static_cast<unsigned>(nx) >= 48u || static_cast<unsigned>(nz) >= 48u ||
        static_cast<unsigned>(ny) >= static_cast<unsigned>(ctx.lightHeight))
      continue;
    const int dist = distCenterXZ(nx, nz);
    if (dist >= fromLevelMinus1)
      continue;

    const bool sameSection =
        (((nx ^ gx) | (ny ^ gy) | (nz ^ gz)) & ~15) == 0;
    if (sameSection) [[likely]] {
      const std::size_t nCell = static_cast<std::size_t>(
          static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
      const int toLevel =
          act.slot->state == -1
              ? static_cast<int>(act.slot->data[nCell])
              : (act.slot->state >= 0 ? act.slot->state
                                      : ctx.getSkyLevel(act.ci, nx, ny, nz));
      if (fromLevelMinus1 <= toLevel)
        continue;
      CompactOptical toOpt;
      if (act.kind == 2) [[likely]] {
        const std::uint16_t pIdx = act.bytes[nCell];
        toOpt = pIdx < act.palCount
                    ? act.pal[pIdx]
                    : slowCompactAtViewCell(ctx, act.view, nCell);
      } else if (act.kind == 1) {
        toOpt = act.singleOpt;
      } else {
        toOpt = ctx.compactAt(act.ci, nx, ny, nz);
        if (act.kind >= 2)
          act.pal = sc.palCompactArena.data() + act.palOffset;
      }
      const int newLevel = fromLevel - static_cast<int>(toOpt.opacity);
      if (newLevel <= toLevel || newLevel <= dist)
        continue;
      const std::uint8_t toShape =
          static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
      if ((toShape != 0u || !fromShapeReady || fromShape != 0u) &&
          compactFaceOccludes(getFromShape(), toShape, dir))
        continue;
      if (!act.eligible)
        continue;
      if (act.slot->state == -1) {
        act.slot->data[nCell] = static_cast<std::uint8_t>(newLevel);
      } else if (act.slot->state >= 0) {
        act.slot->data = sc.acquireSlab(static_cast<std::uint8_t>(act.slot->state));
        act.slot->state = -1;
        act.slot->data[nCell] = static_cast<std::uint8_t>(newLevel);
      } else {
        continue;
      }
      if (newLevel > 1) {
        sc.currentQueue.push(packTask(
            nx, nz, ny, static_cast<std::uint8_t>(newLevel),
            static_cast<std::uint8_t>(63u & ~(1u << (dir ^ 1))),
            (toOpt.shape & 0x80u) != 0u, false));
      }
      continue;
    }

    const int nci = (nz >> 4) * 3 + (nx >> 4);
    if (!ctx.chunks3x3[nci])
      continue;
    const int toLevel = ctx.getSkyLevel(nci, nx, ny, nz);
    if (fromLevelMinus1 <= toLevel)
      continue;
    const CompactOptical toOpt = ctx.compactAt(nci, nx, ny, nz);
    if (act.kind >= 2)
      act.pal = sc.palCompactArena.data() + act.palOffset;
    const int newLevel = fromLevel - static_cast<int>(toOpt.opacity);
    if (newLevel <= toLevel || newLevel <= dist)
      continue;
    const std::uint8_t toShape = static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
    if ((toShape != 0u || !fromShapeReady || fromShape != 0u) &&
        compactFaceOccludes(getFromShape(), toShape, dir))
      continue;
    if (!ctx.setSkyLevel(nci, nx, ny, nz, newLevel))
      continue;
    const std::uint8_t outDirs =
        static_cast<std::uint8_t>(63u & ~(1u << (dir ^ 1)));
    if (newLevel > 1) {
      sc.mainQueue.push(packTask(nx, nz, ny, static_cast<std::uint8_t>(newLevel),
                                 outDirs, (toOpt.shape & 0x80u) != 0u, false));
    }
    if (emptySectionsBelow > 0 && crossedSkySectionEdge(dir, nx & 15, nz & 15)) {
      const int startSy = (ny >> 4) - 1;
      const int endSy = startSy - emptySectionsBelow + 1;
      for (int sy = startSy; sy >= endSy; --sy) {
        if (!ctx.isEligible(nci, sy))
          continue;
        for (int ly = 15; ly >= 0; --ly) {
          const int py = (sy << 4) | ly;
          if (ctx.setSkyLevel(nci, nx, py, nz, newLevel) && newLevel > 1) {
            sc.mainQueue.push(packTask(
                nx, nz, py, static_cast<std::uint8_t>(newLevel), outDirs, true,
                false));
          }
        }
      }
    }
  }
}

TUFF_LIGHT_NOINLINE void runSkyLightBfs(InitialLightContext &ctx) {
  InitialLightScratch &sc = ctx.sc;
  ActiveSkySection act;
  while (!sc.mainQueue.empty()) {
    std::uint64_t t = sc.mainQueue.pop();
    const std::uint32_t nextSec = taskSectionKey(t);
    if (nextSec != act.secKey)
      loadActiveSkySection(ctx, t, nextSec, act);

    for (;;) {
      const int gx = taskGx(t);
      const int gz = taskGz(t);
      const int gy = taskGy(t);
      const int targetLevel = taskLevel(t);
      const std::size_t fromCell = lightIndex(gx, gy, gz);
      std::uint8_t *slotData = act.slot->state == -1 ? act.slot->data : nullptr;
      const int fromLevel =
          slotData != nullptr
              ? static_cast<int>(slotData[fromCell])
              : (act.slot->state >= 0 ? act.slot->state
                                      : ctx.getSkyLevel(act.ci, gx, gy, gz));
      if (fromLevel == targetLevel) {
        const int lx = gx & 15;
        const int ly = gy & 15;
        const int lz = gz & 15;
        const bool isInterior =
            (static_cast<unsigned>(lx - 1) < 14u) &
            (static_cast<unsigned>(ly - 1) < 14u) &
            (static_cast<unsigned>(lz - 1) < 14u);
        if (isInterior && slotData != nullptr && taskFromEmpty(t) &&
            act.kind <= 2) [[likely]] {
          const int fromLevelMinus1 = fromLevel - 1;
          const std::uint64_t basePosBits = t & 0xFFFFFFULL;
          std::uint8_t dirs = taskDirs(t);
          if (act.kind == 2) [[likely]] {
            const std::uint8_t *bytes = act.bytes;
            const CompactOptical *pal = act.pal;
            const std::uint16_t palCount = act.palCount;
            if (act.ci == 4) {
              while (dirs != 0) {
                const int dir = std::countr_zero(dirs);
                dirs &= static_cast<std::uint8_t>(dirs - 1);
                const std::size_t nCell = static_cast<std::size_t>(
                    static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
                const int toLevel = slotData[nCell];
                if (fromLevelMinus1 <= toLevel)
                  continue;
                const std::uint16_t pIdx = bytes[nCell];
                const CompactOptical toOpt =
                    pIdx < palCount ? pal[pIdx]
                                    : slowCompactAtViewCell(ctx, act.view, nCell);
                const int newLevel = fromLevel - static_cast<int>(toOpt.opacity);
                if (newLevel <= toLevel)
                  continue;
                const std::uint8_t toShape =
                    static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
                if (toShape != 0u &&
                    (toShape == 0x7Fu ||
                     (detail::kLightFaceOcclusionTable[0][toShape] &
                      (1u << dir)) != 0u))
                  continue;
                slotData[nCell] = static_cast<std::uint8_t>(newLevel);
                if (newLevel > 1) {
                  sc.currentQueue.push(
                      (basePosBits + kTaskPosDelta[dir]) |
                      (static_cast<std::uint64_t>(newLevel) << 24) |
                      kTaskOutDirsShifted[dir] |
                      (static_cast<std::uint64_t>(toOpt.shape & 0x80u) << 27));
                }
              }
            } else {
              const int baseDist = distCenterXZ(gx, gz);
              if (baseDist - 1 < fromLevelMinus1) {
                const std::int8_t *distDelta = kInteriorDistDelta[act.ci].data();
                while (dirs != 0) {
                  const int dir = std::countr_zero(dirs);
                  dirs &= static_cast<std::uint8_t>(dirs - 1);
                  const int dist = baseDist + distDelta[dir];
                  if (dist >= fromLevelMinus1)
                    continue;
                  const std::size_t nCell = static_cast<std::size_t>(
                      static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
                  const int toLevel = slotData[nCell];
                  if (fromLevelMinus1 <= toLevel)
                    continue;
                  const std::uint16_t pIdx = bytes[nCell];
                  const CompactOptical toOpt =
                      pIdx < palCount
                          ? pal[pIdx]
                          : slowCompactAtViewCell(ctx, act.view, nCell);
                  const int newLevel =
                      fromLevel - static_cast<int>(toOpt.opacity);
                  if (newLevel <= toLevel || newLevel <= dist)
                    continue;
                  const std::uint8_t toShape =
                      static_cast<std::uint8_t>(toOpt.shape & 0x7Fu);
                  if (toShape != 0u &&
                      (toShape == 0x7Fu ||
                       (detail::kLightFaceOcclusionTable[0][toShape] &
                        (1u << dir)) != 0u))
                    continue;
                  slotData[nCell] = static_cast<std::uint8_t>(newLevel);
                  if (newLevel > 1) {
                    sc.currentQueue.push(
                        (basePosBits + kTaskPosDelta[dir]) |
                        (static_cast<std::uint64_t>(newLevel) << 24) |
                        kTaskOutDirsShifted[dir] |
                        (static_cast<std::uint64_t>(toOpt.shape & 0x80u)
                         << 27));
                  }
                }
              }
            }
          } else {
            // act.kind == 1: uniform section (e.g. pure air / pure stone).
            const int newLevel =
                fromLevel - static_cast<int>(act.singleOpt.opacity);
            if (newLevel > 0) {
              const std::uint8_t toShape =
                  static_cast<std::uint8_t>(act.singleOpt.shape & 0x7Fu);
              const std::uint64_t levelEmptyBits =
                  (static_cast<std::uint64_t>(newLevel) << 24) |
                  (static_cast<std::uint64_t>(act.singleOpt.shape & 0x80u)
                   << 27);
              if (act.ci == 4) {
                if (toShape == 0u) [[likely]] {
                  while (dirs != 0) {
                    const int dir = std::countr_zero(dirs);
                    dirs &= static_cast<std::uint8_t>(dirs - 1);
                    const std::size_t nCell = static_cast<std::size_t>(
                        static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
                    if (newLevel <= static_cast<int>(slotData[nCell]))
                      continue;
                    slotData[nCell] = static_cast<std::uint8_t>(newLevel);
                    if (newLevel > 1) {
                      sc.currentQueue.push((basePosBits + kTaskPosDelta[dir]) |
                                           levelEmptyBits |
                                           kTaskOutDirsShifted[dir]);
                    }
                  }
                } else if (toShape != 0x7Fu) {
                  const std::uint8_t occMask =
                      detail::kLightFaceOcclusionTable[0][toShape];
                  dirs &= static_cast<std::uint8_t>(~occMask);
                  while (dirs != 0) {
                    const int dir = std::countr_zero(dirs);
                    dirs &= static_cast<std::uint8_t>(dirs - 1);
                    const std::size_t nCell = static_cast<std::size_t>(
                        static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
                    if (newLevel <= static_cast<int>(slotData[nCell]))
                      continue;
                    slotData[nCell] = static_cast<std::uint8_t>(newLevel);
                    if (newLevel > 1) {
                      sc.currentQueue.push((basePosBits + kTaskPosDelta[dir]) |
                                           levelEmptyBits |
                                           kTaskOutDirsShifted[dir]);
                    }
                  }
                }
              } else {
                const int baseDist = distCenterXZ(gx, gz);
                if (newLevel > baseDist - 1 && toShape != 0x7Fu) {
                  if (toShape != 0u) {
                    dirs &= static_cast<std::uint8_t>(
                        ~detail::kLightFaceOcclusionTable[0][toShape]);
                  }
                  const std::int8_t *distDelta =
                      kInteriorDistDelta[act.ci].data();
                  while (dirs != 0) {
                    const int dir = std::countr_zero(dirs);
                    dirs &= static_cast<std::uint8_t>(dirs - 1);
                    if (newLevel <= baseDist + distDelta[dir])
                      continue;
                    const std::size_t nCell = static_cast<std::size_t>(
                        static_cast<std::ptrdiff_t>(fromCell) + kCellDelta[dir]);
                    if (newLevel <= static_cast<int>(slotData[nCell]))
                      continue;
                    slotData[nCell] = static_cast<std::uint8_t>(newLevel);
                    if (newLevel > 1) {
                      sc.currentQueue.push((basePosBits + kTaskPosDelta[dir]) |
                                           levelEmptyBits |
                                           kTaskOutDirsShifted[dir]);
                    }
                  }
                }
              }
            }
          }
        } else {
          relaxSkyBoundaryOrSlow(ctx, act, t, gx, gy, gz, fromCell, fromLevel);
        }
      }

      if (sc.currentQueue.empty())
        break;
      t = sc.currentQueue.pop();
    }
  }
}

TUFF_LIGHT_NOINLINE void runSkyLightPass(
    InitialLightContext &ctx, std::vector<LightLayerSnapshot> &outLayers) {
  initSkyLightGrid(ctx);
  seedSkyLightSources(ctx);
  if (!ctx.sc.mainQueue.empty())
    runSkyLightBfs(ctx);

  outLayers.resize(static_cast<std::size_t>(ctx.lightSecCount));
  for (int sy = 0; sy < ctx.lightSecCount; ++sy)
    outLayers[static_cast<std::size_t>(sy)] =
        foldSectionSlot(ctx.sc.grid[4][sy]);
}

} // namespace

std::shared_ptr<const ProtoChunkLightSummary>
computeProtoChunkLightSummary(const BaseChunk &chunk,
                              const LightOpticalTable &optical,
                              bool skyLightEnabled) {
  const int secCount = chunk.sectionCount();
  std::array<LightSectionView, kSectionCapacity> views{};
  std::uint64_t seq = 0;
  if (chunk.isProtoChunk()) {
    const auto *proto = static_cast<const ProtoChunk *>(&chunk);
    for (int attempt = 0; attempt < 4; ++attempt) {
      seq = proto->blockMutationSeq();
      captureChunkViews(chunk, views.data(), chunk.minSectionY(), secCount);
      if (proto->blockMutationSeq() == seq)
        break;
    }
  } else {
    captureChunkViews(chunk, views.data(), chunk.minSectionY(), secCount);
  }
  return buildSummaryFromViews(views.data(), chunk.minSectionY(), secCount,
                               optical, skyLightEnabled, seq);
}

std::shared_ptr<PrecomputedChunkLight> computeInitialChunkLight(
    const std::array<const BaseChunk *, 9> &chunks3x3,
    const LightOpticalTable &optical, bool skyLightEnabled) {
  auto result = std::make_shared<PrecomputedChunkLight>();
  const BaseChunk *center = chunks3x3[4];
  if (!center)
    return result;

  const int minSecY = center->minSectionY();
  const int secCount = center->sectionCount();
  const int lightSecCount = secCount + 2;
  if (secCount <= 0 || lightSecCount > InitialLightScratch::kMaxLightSections)
    return result;

  const int minY = minSecY * 16;
  const int sentinel = minY - 1;
  const int lightBottom = (minSecY - 1) * 16;
  const int lightTop = (minSecY + secCount + 1) * 16;
  const int lightHeight = lightSecCount * 16;

  std::array<std::array<LightSectionView, kSectionCapacity>, 9> blockGrid{};
  std::array<std::shared_ptr<const ProtoChunkLightSummary>, 9> summaries{};

  for (int ci = 0; ci < 9; ++ci) {
    const BaseChunk *c = chunks3x3[ci];
    if (!c)
      continue;
    if (c->isProtoChunk()) {
      const auto *proto = static_cast<const ProtoChunk *>(c);
      std::uint64_t seqBefore = 0;
      for (int attempt = 0; attempt < 4; ++attempt) {
        seqBefore = proto->blockMutationSeq();
        captureChunkViews(*c, blockGrid[ci].data(), minSecY, secCount);
        if (proto->blockMutationSeq() == seqBefore)
          break;
      }
      auto summary = proto->lightSummary();
      if (!summary || summary->mutationSeq != seqBefore ||
          summary->skyLightEnabled != skyLightEnabled) {
        summary = buildSummaryFromViews(blockGrid[ci].data(), minSecY, secCount,
                                        optical, skyLightEnabled, seqBefore);
        if (proto->blockMutationSeq() == seqBefore) {
          proto->setLightSummary(summary);
        }
      }
      summaries[ci] = std::move(summary);
    } else {
      captureChunkViews(*c, blockGrid[ci].data(), minSecY, secCount);
      summaries[ci] = buildSummaryFromViews(blockGrid[ci].data(), minSecY,
                                            secCount, optical, skyLightEnabled);
    }
  }

  thread_local InitialLightScratch scratch;
  scratch.resetGrid(lightSecCount);
  scratch.resetFastProps(secCount);

  InitialLightContext ctx{
      scratch,   chunks3x3,  blockGrid, summaries, optical,  minSecY,
      secCount,  lightSecCount, minY,    sentinel,  lightBottom, lightTop,
      lightHeight};

  runBlockLightPass(ctx, result->blockLayers);
  if (skyLightEnabled) {
    runSkyLightPass(ctx, result->skyLayers);
    result->skySources = summaries[4]->skySources;
    result->hasSkySources = true;
  }

  result->isLightOn = true;
  result->skyLightEnabled = skyLightEnabled;
  result->unsupportedCells = summaries[4] ? summaries[4]->unsupportedCells : 0;
  result->nonEmptySectionMask =
      summaries[4] ? summaries[4]->nonEmptySectionMask : 0;
  return result;
}

} // namespace tuff
