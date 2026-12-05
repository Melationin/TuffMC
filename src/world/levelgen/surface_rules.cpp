#include "tuff/world/levelgen/surface_rules.hpp"

#include "tuff/world/levelgen/noise_router.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace tuff::worldgen {
namespace {

BlockState stateFromNameOrDefault(const char *name) {
  return BlockState(std::string(name));
}

std::int64_t packColumn(int x, int z) noexcept {
  return (static_cast<std::int64_t>(x) & 0xFFFFFFFFLL) |
         ((static_cast<std::int64_t>(z) & 0xFFFFFFFFLL) << 32);
}

int floorInt(double v) noexcept {
  const int i = static_cast<int>(v);
  return v < static_cast<double>(i) ? i - 1 : i;
}

float lerpFloat(float t, float a, float b) noexcept { return a + t * (b - a); }

float lerp2Float(float t1, float t2, int a00, int a10, int a01,
                 int a11) noexcept {
  return lerpFloat(t2, lerpFloat(t1, static_cast<float>(a00), static_cast<float>(a10)),
                   lerpFloat(t1, static_cast<float>(a01), static_cast<float>(a11)));
}

double mapDouble(double value, double fromMin, double fromMax, double toMin,
                 double toMax) noexcept {
  return worldgen_math::lerp((value - fromMin) / (fromMax - fromMin), toMin,
                             toMax);
}

int nextIntBetweenInclusive(RandomSource &rng, int minVal, int maxInclusive) {
  return rng.nextInt(maxInclusive - minVal + 1) + minVal;
}

std::array<BlockState, 192> generateClayBands(RandomSource &rng) {
  std::array<BlockState, 192> bands{};
  const BlockState terracotta = stateFromNameOrDefault("minecraft:terracotta");
  const BlockState orange =
      stateFromNameOrDefault("minecraft:orange_terracotta");
  const BlockState yellow =
      stateFromNameOrDefault("minecraft:yellow_terracotta");
  const BlockState brown = stateFromNameOrDefault("minecraft:brown_terracotta");
  const BlockState red = stateFromNameOrDefault("minecraft:red_terracotta");
  const BlockState white = stateFromNameOrDefault("minecraft:white_terracotta");
  const BlockState lightGray =
      stateFromNameOrDefault("minecraft:light_gray_terracotta");

  bands.fill(terracotta);
  for (int i = 0; i < 192; ++i) {
    i += rng.nextInt(5) + 1;
    if (i < 192)
      bands[static_cast<std::size_t>(i)] = orange;
  }

  auto makeBands = [&](int baseWidth, const BlockState &state) {
    const int bandCount = nextIntBetweenInclusive(rng, 6, 15);
    for (int i = 0; i < bandCount; ++i) {
      const int width = baseWidth + rng.nextInt(3);
      const int start = rng.nextInt(192);
      for (int p = 0; start + p < 192 && p < width; ++p)
        bands[static_cast<std::size_t>(start + p)] = state;
    }
  };
  makeBands(1, yellow);
  makeBands(2, brown);
  makeBands(1, red);

  const int whiteCount = nextIntBetweenInclusive(rng, 9, 15);
  int ix = 0;
  for (int start = 0; ix < whiteCount && start < 192;
       start += rng.nextInt(16) + 4) {
    bands[static_cast<std::size_t>(start)] = white;
    if (start - 1 > 0 && rng.nextBoolean())
      bands[static_cast<std::size_t>(start - 1)] = lightGray;
    if (start + 1 < 192 && rng.nextBoolean())
      bands[static_cast<std::size_t>(start + 1)] = lightGray;
    ++ix;
  }
  return bands;
}

struct CondCacheEntry {
  std::int64_t lastUpdate = std::numeric_limits<std::int64_t>::min();
  bool result = false;
};

inline constexpr std::uint32_t kNoSurfaceBlock = 0xFFFFFFFFu;

struct PreparedCondNode {
  const SurfaceConditionNode *src = nullptr;
  std::shared_ptr<const NormalNoise> noise;
  PositionalRandomFactory randomFactory;
  double minThreshold = 0.0;
  double maxThreshold = 0.0;
  int resolvedTrueBelow = 0;
  int resolvedFalseAbove = 0;
  int resolvedAnchorY = 0;
  int surfaceDepthMultiplier = 0;
  int offset = 0;
  int secondaryDepthRange = 0;
  int innerNotIdx = -1;
  int biomeBit = -1;
  SurfaceConditionKind kind = SurfaceConditionKind::Hole;
  bool addStoneDepth = false;
  bool addSurfaceDepth = false;
  bool ceiling = false;
  std::vector<std::uint64_t> biomeMask;
};

struct PreparedRuleNode {
  SurfaceRuleKind kind = SurfaceRuleKind::Block;
  BlockState::Id blockId = 0;
  int condIdx = -1;
  int thenRuleIdx = -1;
  std::uint32_t seqStart = 0;
  std::uint32_t seqCount = 0;
};

struct PartialSurfaceOutcome {
  enum class Kind : std::uint8_t {
    Keep = 0,
    Place = 1,
    Evaluate = 2,
  };
  Kind kind = Kind::Evaluate;
  BlockState::Id blockId = 0;
};

enum class TriBool : std::uint8_t {
  False = 0,
  True = 1,
  Unknown = 2,
};

struct SurfaceBiomeClasses {
  static constexpr std::uint16_t kInvalidClass = 0xFFFFu;
  std::vector<std::uint16_t> classOfBiome;
  std::vector<PartialSurfaceOutcome> belowPreliminary;
  std::vector<PreparedRuleNode> specRuleNodes;
  std::vector<int> specSeqChildren;
  std::vector<int> specRootAbove;
  std::vector<int> specRootBelow;
  std::vector<std::uint8_t> specUsesCeilingAbove;
  std::vector<std::uint8_t> specUsesCeilingBelow;
  int minY = 0;
  int height = 0;
  bool hasBelowPreliminary = false;
  bool hasSpecialized = false;

  std::uint16_t classFor(std::uint16_t biomeId) const noexcept {
    return biomeId < classOfBiome.size() ? classOfBiome[biomeId] : kInvalidClass;
  }

  PartialSurfaceOutcome belowPreliminaryOutcome(std::uint16_t classId,
                                                int blockY) const noexcept {
    if (!hasBelowPreliminary || classId == kInvalidClass)
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
    const int relY = blockY - minY;
    if (static_cast<unsigned>(relY) >= static_cast<unsigned>(height))
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
    const std::size_t idx =
        static_cast<std::size_t>(classId) * static_cast<std::size_t>(height) +
        static_cast<std::size_t>(relY);
    return idx < belowPreliminary.size()
               ? belowPreliminary[idx]
               : PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
  }
};

inline std::int64_t lcgNextBiome(std::int64_t rval, std::int64_t c) noexcept {
  std::uint64_t u = static_cast<std::uint64_t>(rval);
  u *= u * 6364136223846793005ULL + 1442695040888963407ULL;
  return static_cast<std::int64_t>(u + static_cast<std::uint64_t>(c));
}

inline double biomeFiddleVal(std::int64_t rval) noexcept {
  const std::uint64_t shifted = static_cast<std::uint64_t>(rval >> 24);
  const double uniform = static_cast<double>(shifted & 1023ULL) / 1024.0;
  return (uniform - 0.5) * 0.9;
}

class SurfaceQuartBiomes {
public:
  static constexpr std::uint16_t kUnread = 0xFFFEu;
  static constexpr int kRingSide = 6;
  static constexpr int kGroupSide = 5;

  struct UniformGroup {
    std::uint8_t state = 0; // 0: unchecked, 1: non-uniform, 2: uniform
    std::uint16_t biomeId = WorldgenRegistries::kInvalidBiomeId;
    std::uint16_t classId = SurfaceBiomeClasses::kInvalidClass;
  };

  bool init(const ProtoChunk &chunk, const WorldgenRegistries &registries,
            const BiomeManager::NoiseBiomeReader &neighborReader,
            const SurfaceBiomeClasses *classes) {
    registries_ = &registries;
    neighborReader_ = &neighborReader;
    classes_ = classes;
    chunkQuartX_ = chunk.pos().x << 2;
    chunkQuartZ_ = chunk.pos().z << 2;
    minQuartY_ = chunk.minY() >> 2;
    totalQuartsY_ = chunk.sectionCount() * 4;
    ringMinQy_ = minQuartY_ - 1;
    ringQuartsY_ = totalQuartsY_ + 2;

    const std::size_t regBiomeCount = registries.biomeCount();
    if (regBiomeCount == 0 || totalQuartsY_ <= 0)
      return false;

    const BiomeId defaultBiomeId = chunk.defaultBiomeId();
    if (defaultBiomeId == WorldgenRegistries::kInvalidBiomeId ||
        defaultBiomeId >= regBiomeCount)
      return false;

    interior_.resize(static_cast<std::size_t>(totalQuartsY_) * 16u);
    const int secCount = chunk.sectionCount();
    for (int s = 0; s < secCount; ++s) {
      const BiomePalettedContainer &sb =
          chunk.biomeSections[static_cast<std::size_t>(s)];
      const std::size_t base = static_cast<std::size_t>(s) * 64u;
      if (sb.isSingle()) {
        const BiomeId bid = sb.singleValue();
        if (bid == WorldgenRegistries::kInvalidBiomeId || bid >= regBiomeCount)
          return false;
        std::fill_n(interior_.data() + base, 64u, bid);
      } else {
        const auto *st = sb.storage();
        if (!st->isDirect()) {
          for (std::uint16_t p = 0; p < st->paletteSize; ++p) {
            if (st->palettePtr[p] == WorldgenRegistries::kInvalidBiomeId ||
                st->palettePtr[p] >= regBiomeCount)
              return false;
          }
          for (std::size_t cell = 0; cell < 64u; ++cell)
            interior_[base + cell] = st->valueAt(cell);
        } else {
          for (std::size_t cell = 0; cell < 64u; ++cell) {
            const BiomeId bid = st->valueAt(cell);
            if (bid == WorldgenRegistries::kInvalidBiomeId ||
                bid >= regBiomeCount)
              return false;
            interior_[base + cell] = bid;
          }
        }
      }
    }

    ring_.assign(
        static_cast<std::size_t>(ringQuartsY_ * kRingSide * kRingSide), kUnread);
    if (classes_ && !classes_->classOfBiome.empty()) {
      uniformGroups_.assign(
          static_cast<std::size_t>((totalQuartsY_ + 1) * kGroupSide * kGroupSide),
          UniformGroup{});
    }
    return true;
  }

  std::uint16_t biomeAt(int qx, int qy, int qz) {
    const int localQx = qx - chunkQuartX_;
    const int localQz = qz - chunkQuartZ_;
    if (static_cast<unsigned>(localQx) < 4u &&
        static_cast<unsigned>(localQz) < 4u) {
      const int relQy = std::clamp(qy - minQuartY_, 0, totalQuartsY_ - 1);
      const std::size_t secIdx = static_cast<std::size_t>(relQy >> 2);
      const std::size_t localQy = static_cast<std::size_t>(relQy & 3);
      return interior_[secIdx * 64u + (localQy << 4) +
                       (static_cast<std::size_t>(localQz) << 2) +
                       static_cast<std::size_t>(localQx)];
    }
    const int rx = localQx + 1;
    const int rz = localQz + 1;
    const int ry = qy - ringMinQy_;
    if (static_cast<unsigned>(rx) < static_cast<unsigned>(kRingSide) &&
        static_cast<unsigned>(rz) < static_cast<unsigned>(kRingSide) &&
        static_cast<unsigned>(ry) < static_cast<unsigned>(ringQuartsY_)) {
      std::uint16_t &slot = ring_[static_cast<std::size_t>(
          (ry * kRingSide + rz) * kRingSide + rx)];
      if (slot == kUnread) {
        slot = registries_->findBiomeId((*neighborReader_)(qx, qy, qz));
      }
      return slot;
    }
    return registries_->findBiomeId((*neighborReader_)(qx, qy, qz));
  }

  bool uniformGroup(int parentX, int parentY, int parentZ,
                    std::uint16_t &outBiomeId, std::uint16_t &outClassId) {
    if (!classes_ || uniformGroups_.empty())
      return false;
    const int gx = parentX - (chunkQuartX_ - 1);
    const int gz = parentZ - (chunkQuartZ_ - 1);
    const int gy = parentY - (minQuartY_ - 1);
    if (static_cast<unsigned>(gx) >= static_cast<unsigned>(kGroupSide) ||
        static_cast<unsigned>(gz) >= static_cast<unsigned>(kGroupSide) ||
        static_cast<unsigned>(gy) >=
            static_cast<unsigned>(totalQuartsY_ + 1)) {
      return classifyGroup(parentX, parentY, parentZ, outBiomeId, outClassId);
    }
    UniformGroup &g = uniformGroups_[static_cast<std::size_t>(
        (gy * kGroupSide + gz) * kGroupSide + gx)];
    if (g.state == 0) {
      std::uint16_t bid = WorldgenRegistries::kInvalidBiomeId;
      std::uint16_t cid = SurfaceBiomeClasses::kInvalidClass;
      if (classifyGroup(parentX, parentY, parentZ, bid, cid)) {
        g.state = 2;
        g.biomeId = bid;
        g.classId = cid;
      } else {
        g.state = 1;
      }
    }
    if (g.state == 2) {
      outBiomeId = g.biomeId;
      outClassId = g.classId;
      return true;
    }
    return false;
  }

  const SurfaceBiomeClasses *classes() const noexcept { return classes_; }

private:
  bool classifyGroup(int parentX, int parentY, int parentZ,
                     std::uint16_t &outBiomeId, std::uint16_t &outClassId) {
    const std::uint16_t id0 = biomeAt(parentX, parentY, parentZ);
    const std::uint16_t c0 = classes_->classFor(id0);
    if (c0 == SurfaceBiomeClasses::kInvalidClass)
      return false;
    for (int i = 1; i < 8; ++i) {
      const std::uint16_t id =
          biomeAt(parentX + ((i & 4) != 0 ? 1 : 0),
                  parentY + ((i & 2) != 0 ? 1 : 0),
                  parentZ + ((i & 1) != 0 ? 1 : 0));
      if (classes_->classFor(id) != c0)
        return false;
    }
    outBiomeId = id0;
    outClassId = c0;
    return true;
  }

  const WorldgenRegistries *registries_ = nullptr;
  const BiomeManager::NoiseBiomeReader *neighborReader_ = nullptr;
  const SurfaceBiomeClasses *classes_ = nullptr;
  int chunkQuartX_ = 0;
  int chunkQuartZ_ = 0;
  int minQuartY_ = 0;
  int totalQuartsY_ = 0;
  int ringMinQy_ = 0;
  int ringQuartsY_ = 0;
  std::vector<std::uint16_t> interior_;
  std::vector<std::uint16_t> ring_;
  std::vector<UniformGroup> uniformGroups_;
};

class FuzzedBiomeColumn {
public:
  struct Candidate {
    double yFiddle = 0.0;
    double xDistSq = 0.0;
    double zDistSq = 0.0;
  };

  FuzzedBiomeColumn(SurfaceQuartBiomes &quarts, std::int64_t biomeZoomSeed,
                    int blockX, int blockZ) noexcept
      : quarts_(quarts), seed_(biomeZoomSeed) {
    const int absX = blockX - 2;
    const int absZ = blockZ - 2;
    parentX_ = absX >> 2;
    parentZ_ = absZ >> 2;
    fractX_ = static_cast<double>(absX & 3) / 4.0;
    fractZ_ = static_cast<double>(absZ & 3) / 4.0;
    rvalAfterCx_[0] = lcgNextBiome(seed_, parentX_);
    rvalAfterCx_[1] = lcgNextBiome(seed_, parentX_ + 1);
  }

  std::uint16_t get(int blockY) {
    const int absY = blockY - 2;
    const int parentY = absY >> 2;
    const double fractY = static_cast<double>(absY & 3) / 4.0;
    if (parentY != cachedParentY_) {
      recomputeCandidates(parentY);
    }
    int minI = 0;
    double minDist = std::numeric_limits<double>::infinity();
    for (int i = 0; i < 8; ++i) {
      const double dy = (i & 2) == 0 ? fractY : fractY - 1.0;
      const Candidate &c = candidates_[static_cast<std::size_t>(i)];
      const double d = dy + c.yFiddle;
      const double dist = c.zDistSq + d * d + c.xDistSq;
      if (minDist > dist) {
        minI = i;
        minDist = dist;
      }
    }
    return quarts_.biomeAt(parentX_ + ((minI & 4) != 0 ? 1 : 0),
                           parentY + ((minI & 2) != 0 ? 1 : 0),
                           parentZ_ + ((minI & 1) != 0 ? 1 : 0));
  }

  std::uint16_t getForSurfaceRule(int blockY) {
    if (ensureUniformClass(blockY))
      return uniformBiomeId_;
    return get(blockY);
  }

  std::uint16_t resolveClassForSurfaceRule(int blockY,
                                           std::uint16_t &outBiomeId) {
    if (ensureUniformClass(blockY)) {
      outBiomeId = uniformBiomeId_;
      return uniformClassId_;
    }
    const std::uint16_t bid = get(blockY);
    outBiomeId = bid;
    const SurfaceBiomeClasses *classes = quarts_.classes();
    return classes ? classes->classFor(bid) : SurfaceBiomeClasses::kInvalidClass;
  }

  PartialSurfaceOutcome belowPreliminaryOutcome(int blockY) {
    const SurfaceBiomeClasses *classes = quarts_.classes();
    if (!classes || !classes->hasBelowPreliminary)
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
    if (!ensureUniformClass(blockY))
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
    return classes->belowPreliminaryOutcome(uniformClassId_, blockY);
  }

private:
  bool ensureUniformClass(int blockY) {
    const int parentY = (blockY - 2) >> 2;
    if (parentY != classParentY_) {
      classParentY_ = parentY;
      hasUniform_ = quarts_.uniformGroup(parentX_, parentY, parentZ_,
                                         uniformBiomeId_, uniformClassId_);
    }
    return hasUniform_;
  }

  void computeCyGroup(int cy, bool high) noexcept {
    const int baseIdx = high ? 2 : 0;
    for (int cxIdx = 0; cxIdx < 2; ++cxIdx) {
      const int cx = parentX_ + cxIdx;
      const double dx = cxIdx == 0 ? fractX_ : fractX_ - 1.0;
      const std::int64_t rvalCy = lcgNextBiome(rvalAfterCx_[cxIdx], cy);
      for (int czOff = 0; czOff < 2; ++czOff) {
        const int cz = parentZ_ + czOff;
        const double dz = czOff == 0 ? fractZ_ : fractZ_ - 1.0;
        std::int64_t rval = lcgNextBiome(rvalCy, cz);
        rval = lcgNextBiome(rval, cx);
        rval = lcgNextBiome(rval, cy);
        rval = lcgNextBiome(rval, cz);
        const double fx = biomeFiddleVal(rval);
        rval = lcgNextBiome(rval, seed_);
        const double fy = biomeFiddleVal(rval);
        rval = lcgNextBiome(rval, seed_);
        const double fz = biomeFiddleVal(rval);
        const double xTerm = dx + fx;
        const double zTerm = dz + fz;
        candidates_[static_cast<std::size_t>(cxIdx * 4 + baseIdx + czOff)] =
            Candidate{fy, xTerm * xTerm, zTerm * zTerm};
      }
    }
  }

  void recomputeCandidates(int parentY) noexcept {
    if (cachedParentY_ != std::numeric_limits<int>::min() &&
        parentY == cachedParentY_ - 1) {
      candidates_[2] = candidates_[0];
      candidates_[3] = candidates_[1];
      candidates_[6] = candidates_[4];
      candidates_[7] = candidates_[5];
      computeCyGroup(parentY, false);
    } else {
      computeCyGroup(parentY, false);
      computeCyGroup(parentY + 1, true);
    }
    cachedParentY_ = parentY;
  }

  SurfaceQuartBiomes &quarts_;
  std::int64_t seed_ = 0;
  int parentX_ = 0;
  int parentZ_ = 0;
  double fractX_ = 0.0;
  double fractZ_ = 0.0;
  std::int64_t rvalAfterCx_[2]{};
  int cachedParentY_ = std::numeric_limits<int>::min();
  std::array<Candidate, 8> candidates_{};
  int classParentY_ = std::numeric_limits<int>::min();
  bool hasUniform_ = false;
  std::uint16_t uniformBiomeId_ = WorldgenRegistries::kInvalidBiomeId;
  std::uint16_t uniformClassId_ = SurfaceBiomeClasses::kInvalidClass;
};

struct RuleEvalContext {
  const SurfaceSystem &system;
  RandomState &randomState;
  ProtoChunk &chunk;
  NoiseChunk &noiseChunk;
  const BiomeManager &biomeManager;
  const BiomeManager::NoiseBiomeReader &noiseBiomeReader;
  const WorldgenRegistries &registries;
  int genMinY = -64;
  int genDepth = 384;
  FuzzedBiomeColumn *fuzzedCol = nullptr;
  const std::array<int, 256> *surfaceHeights = nullptr;

  bool hasLastCellOrigin = false;
  std::int64_t lastCellOrigin = 0;
  std::array<int, 4> preliminarySurfaceCache{};

  std::int64_t lastUpdateXZ = std::numeric_limits<std::int64_t>::min() + 1;
  int blockX = 0;
  int blockZ = 0;
  int surfaceDepth = 0;
  std::int64_t lastSurfaceDepth2Update = std::numeric_limits<std::int64_t>::min();
  double surfaceSecondary = 0.0;
  std::int64_t lastMinSurfaceLevelUpdate = std::numeric_limits<std::int64_t>::min();
  int minSurfaceLevel = 0;

  std::int64_t lastUpdateY = std::numeric_limits<std::int64_t>::min() + 1;
  int blockY = 0;
  int waterHeight = std::numeric_limits<int>::min();
  int stoneDepthBelow = 0;
  int stoneDepthAbove = 0;

  bool biomeCached = false;
  std::uint16_t cachedBiomeIdNum = WorldgenRegistries::kInvalidBiomeId;
  std::string_view cachedBiomeId;

  // 4×4×4 Quart 角点缓存：同一纵列 y 连续下降时跨 Y 带复用顶部 4 角点，
  // 且当 8 角点同群系时完全跳过 getFiddledDistance 与底层群系查询。
  bool hasCornerCube = false;
  int cornerParentX = 0;
  int cornerParentY = 0;
  int cornerParentZ = 0;
  bool cornerUniform = false;
  std::array<std::string_view, 8> cornerNames{};
  std::array<std::uint16_t, 8> cornerIds{};

  std::vector<CondCacheEntry> condCache;

  RuleEvalContext(const SurfaceSystem &sys, RandomState &rs, ProtoChunk &c,
                  NoiseChunk &nc, const BiomeManager &bm,
                  const BiomeManager::NoiseBiomeReader &nbr,
                  const WorldgenRegistries &reg, int minY, int depth,
                  std::size_t condCount)
      : system(sys), randomState(rs), chunk(c), noiseChunk(nc),
        biomeManager(bm), noiseBiomeReader(nbr), registries(reg),
        genMinY(minY), genDepth(depth), condCache(condCount) {
    cornerIds.fill(WorldgenRegistries::kInvalidBiomeId);
  }

  void updateXZ(int x, int z) {
    ++lastUpdateXZ;
    ++lastUpdateY;
    blockX = x;
    blockZ = z;
    surfaceDepth = system.getSurfaceDepth(x, z);
    biomeCached = false;
  }

  void updateY(int above, int below, int waterH, int x, int y, int z) {
    ++lastUpdateY;
    biomeCached = false;
    blockY = y;
    waterHeight = waterH;
    stoneDepthBelow = below;
    stoneDepthAbove = above;
    (void)x;
    (void)z;
  }

  void updateYWithBiome(int above, int below, int waterH, int y,
                        std::uint16_t biomeIdNum) noexcept {
    ++lastUpdateY;
    biomeCached = true;
    cachedBiomeIdNum = biomeIdNum;
    cachedBiomeId = {};
    blockY = y;
    waterHeight = waterH;
    stoneDepthBelow = below;
    stoneDepthAbove = above;
  }

  static int floorDiv4(int v) noexcept { return v >= 0 ? (v >> 2) : ((v - 3) / 4); }

  void ensureBiomeResolved() {
    if (biomeCached)
      return;
    if (fuzzedCol != nullptr) {
      const std::uint16_t bid = fuzzedCol->getForSurfaceRule(blockY);
      if (bid != WorldgenRegistries::kInvalidBiomeId) {
        cachedBiomeIdNum = bid;
        cachedBiomeId = registries.biomeName(bid);
        biomeCached = true;
        return;
      }
    }
    const int absX = blockX - 2;
    const int absY = blockY - 2;
    const int absZ = blockZ - 2;
    const int pX = floorDiv4(absX);
    const int pY = floorDiv4(absY);
    const int pZ = floorDiv4(absZ);

    if (!hasCornerCube || pX != cornerParentX || pZ != cornerParentZ ||
        pY != cornerParentY) {
      if (hasCornerCube && pX == cornerParentX && pZ == cornerParentZ &&
          pY == cornerParentY - 1) {
        // 原 (yEven=true -> pY_old) 变为新的 (yEven=false -> pY_new + 1)
        constexpr int kMoveIdx[4] = {0, 1, 4, 5};
        for (int idx : kMoveIdx) {
          cornerNames[static_cast<std::size_t>(idx | 2)] =
              cornerNames[static_cast<std::size_t>(idx)];
          cornerIds[static_cast<std::size_t>(idx | 2)] =
              cornerIds[static_cast<std::size_t>(idx)];
          const int cx = (idx & 4) == 0 ? pX : pX + 1;
          const int cz = (idx & 1) == 0 ? pZ : pZ + 1;
          const std::string_view name = noiseBiomeReader(cx, pY, cz);
          cornerNames[static_cast<std::size_t>(idx)] = name;
          cornerIds[static_cast<std::size_t>(idx)] = registries.findBiomeId(name);
        }
      } else {
        for (int i = 0; i < 8; ++i) {
          const int cx = (i & 4) == 0 ? pX : pX + 1;
          const int cy = (i & 2) == 0 ? pY : pY + 1;
          const int cz = (i & 1) == 0 ? pZ : pZ + 1;
          const std::string_view name = noiseBiomeReader(cx, cy, cz);
          cornerNames[static_cast<std::size_t>(i)] = name;
          cornerIds[static_cast<std::size_t>(i)] = registries.findBiomeId(name);
        }
      }
      hasCornerCube = true;
      cornerParentX = pX;
      cornerParentY = pY;
      cornerParentZ = pZ;
      const std::uint16_t id0 = cornerIds[0];
      if (id0 != WorldgenRegistries::kInvalidBiomeId) {
        cornerUniform = true;
        for (int i = 1; i < 8; ++i) {
          if (cornerIds[static_cast<std::size_t>(i)] != id0) {
            cornerUniform = false;
            break;
          }
        }
      } else {
        const std::string_view n0 = cornerNames[0];
        cornerUniform = true;
        for (int i = 1; i < 8; ++i) {
          if (cornerNames[static_cast<std::size_t>(i)] != n0) {
            cornerUniform = false;
            break;
          }
        }
      }
    }

    if (cornerUniform) {
      cachedBiomeId = cornerNames[0];
      cachedBiomeIdNum = cornerIds[0];
      biomeCached = true;
      return;
    }

    const int minI = BiomeManager::pickCornerIndex(
        biomeManager.biomeZoomSeed(), pX, pY, pZ, absX, absY, absZ);
    cachedBiomeId = cornerNames[static_cast<std::size_t>(minI)];
    cachedBiomeIdNum = cornerIds[static_cast<std::size_t>(minI)];
    biomeCached = true;
  }

  std::string_view currentBiomeId() {
    ensureBiomeResolved();
    if (cachedBiomeId.empty() &&
        cachedBiomeIdNum != WorldgenRegistries::kInvalidBiomeId) {
      cachedBiomeId = registries.biomeName(cachedBiomeIdNum);
    }
    return cachedBiomeId;
  }

  std::uint16_t currentBiomeNum() {
    ensureBiomeResolved();
    return cachedBiomeIdNum;
  }

  double getSurfaceSecondary() {
    if (lastSurfaceDepth2Update != lastUpdateXZ) {
      lastSurfaceDepth2Update = lastUpdateXZ;
      surfaceSecondary = system.getSurfaceSecondary(blockX, blockZ);
    }
    return surfaceSecondary;
  }

  int getMinSurfaceLevel() {
    if (lastMinSurfaceLevelUpdate != lastUpdateXZ) {
      lastMinSurfaceLevelUpdate = lastUpdateXZ;
      const int cellX = blockX >> 4;
      const int cellZ = blockZ >> 4;
      const std::int64_t origin = packColumn(cellX, cellZ);
      if (!hasLastCellOrigin || lastCellOrigin != origin) {
        hasLastCellOrigin = true;
        lastCellOrigin = origin;
        preliminarySurfaceCache[0] =
            noiseChunk.preliminarySurfaceLevel(cellX << 4, cellZ << 4);
        preliminarySurfaceCache[1] =
            noiseChunk.preliminarySurfaceLevel((cellX + 1) << 4, cellZ << 4);
        preliminarySurfaceCache[2] =
            noiseChunk.preliminarySurfaceLevel(cellX << 4, (cellZ + 1) << 4);
        preliminarySurfaceCache[3] = noiseChunk.preliminarySurfaceLevel(
            (cellX + 1) << 4, (cellZ + 1) << 4);
      }
      const int prelim = floorInt(static_cast<double>(lerp2Float(
          static_cast<float>(blockX & 15) / 16.0f,
          static_cast<float>(blockZ & 15) / 16.0f, preliminarySurfaceCache[0],
          preliminarySurfaceCache[1], preliminarySurfaceCache[2],
          preliminarySurfaceCache[3])));
      minSurfaceLevel = prelim + surfaceDepth - 8;
    }
    return minSurfaceLevel;
  }
};

bool testPreparedCondition(const PreparedCondNode *conds, int condIdx,
                           RuleEvalContext &ctx);

bool computePreparedXZ(const PreparedCondNode &c, RuleEvalContext &ctx) {
  if (c.kind == SurfaceConditionKind::NoiseThreshold) {
    const double v =
        c.noise->getValueXZ(static_cast<double>(ctx.blockX),
                            static_cast<double>(ctx.blockZ));
    return v >= c.minThreshold && v <= c.maxThreshold;
  }
  const int lx = ctx.blockX & 15;
  const int lz = ctx.blockZ & 15;
  const int zNorth = std::max(lz - 1, 0);
  const int zSouth = std::min(lz + 1, 15);
  if (ctx.surfaceHeights != nullptr) [[likely]] {
    const auto &sh = *ctx.surfaceHeights;
    const int hNorth = sh[static_cast<std::size_t>((zNorth << 4) | lx)];
    const int hSouth = sh[static_cast<std::size_t>((zSouth << 4) | lx)];
    if (hSouth >= hNorth + 4)
      return true;
    const int xWest = std::max(lx - 1, 0);
    const int xEast = std::min(lx + 1, 15);
    const int hWest = sh[static_cast<std::size_t>((lz << 4) | xWest)];
    const int hEast = sh[static_cast<std::size_t>((lz << 4) | xEast)];
    return hWest >= hEast + 4;
  }
  const int hNorth =
      ctx.chunk.getHeight(HeightmapType::WorldSurfaceWG, lx, zNorth);
  const int hSouth =
      ctx.chunk.getHeight(HeightmapType::WorldSurfaceWG, lx, zSouth);
  if (hSouth >= hNorth + 4)
    return true;
  const int xWest = std::max(lx - 1, 0);
  const int xEast = std::min(lx + 1, 15);
  const int hWest =
      ctx.chunk.getHeight(HeightmapType::WorldSurfaceWG, xWest, lz);
  const int hEast =
      ctx.chunk.getHeight(HeightmapType::WorldSurfaceWG, xEast, lz);
  return hWest >= hEast + 4;
}

bool computePreparedY(const PreparedCondNode &c, RuleEvalContext &ctx) {
  switch (c.kind) {
  case SurfaceConditionKind::Biome: {
    const std::uint16_t bid = ctx.currentBiomeNum();
    if (bid != WorldgenRegistries::kInvalidBiomeId)
      return WorldgenRegistries::biomeMatchesMask(bid, c.biomeMask);
    const std::string_view id = ctx.currentBiomeId();
    return std::find(c.src->biomes.begin(), c.src->biomes.end(), id) !=
           c.src->biomes.end();
  }
  case SurfaceConditionKind::VerticalGradient: {
    const int y = ctx.blockY;
    const double prob = mapDouble(
        static_cast<double>(y), static_cast<double>(c.resolvedTrueBelow),
        static_cast<double>(c.resolvedFalseAbove), 1.0, 0.0);
    AnyRandomSource rng = c.randomFactory.at(ctx.blockX, y, ctx.blockZ);
    return static_cast<double>(rng.nextFloat()) < prob;
  }
  case SurfaceConditionKind::Temperature: {
    const std::uint16_t bid = ctx.currentBiomeNum();
    const BiomeClimateProperties *clim =
        bid != WorldgenRegistries::kInvalidBiomeId
            ? ctx.registries.biomeClimateById(bid)
            : ctx.registries.findBiomeClimate(ctx.currentBiomeId());
    const BiomeClimateProperties def{};
    const BiomeClimateProperties &props = clim ? *clim : def;
    return props.coldEnoughToSnow(ctx.blockX, ctx.blockY, ctx.blockZ,
                                  ctx.system.seaLevel());
  }
  case SurfaceConditionKind::StoneDepth: {
    const int depth = c.ceiling ? ctx.stoneDepthBelow : ctx.stoneDepthAbove;
    const int depthAdd = c.addSurfaceDepth ? ctx.surfaceDepth : 0;
    const int secAdd = static_cast<int>(mapDouble(
        ctx.getSurfaceSecondary(), -1.0, 1.0, 0.0,
        static_cast<double>(c.secondaryDepthRange)));
    return depth <= 1 + c.offset + depthAdd + secAdd;
  }
  default:
    return false;
  }
}

bool testPreparedCondition(const PreparedCondNode *conds, int condIdx,
                           RuleEvalContext &ctx) {
  const PreparedCondNode &c = conds[condIdx];
  switch (c.kind) {
  case SurfaceConditionKind::Hole:
    return ctx.surfaceDepth <= 0;
  case SurfaceConditionKind::AbovePreliminarySurface:
    return ctx.blockY >= ctx.getMinSurfaceLevel();
  case SurfaceConditionKind::YAbove: {
    const int lhs = ctx.blockY + (c.addStoneDepth ? ctx.stoneDepthAbove : 0);
    const int rhs =
        c.resolvedAnchorY + ctx.surfaceDepth * c.surfaceDepthMultiplier;
    return lhs >= rhs;
  }
  case SurfaceConditionKind::Water: {
    if (ctx.waterHeight == std::numeric_limits<int>::min())
      return true;
    const int lhs = ctx.blockY + (c.addStoneDepth ? ctx.stoneDepthAbove : 0);
    const int rhs = ctx.waterHeight + c.offset +
                    ctx.surfaceDepth * c.surfaceDepthMultiplier;
    return lhs >= rhs;
  }
  case SurfaceConditionKind::StoneDepth: {
    if (c.secondaryDepthRange == 0) {
      const int depth = c.ceiling ? ctx.stoneDepthBelow : ctx.stoneDepthAbove;
      const int depthAdd = c.addSurfaceDepth ? ctx.surfaceDepth : 0;
      return depth <= 1 + c.offset + depthAdd;
    }
    CondCacheEntry &slot = ctx.condCache[static_cast<std::size_t>(condIdx)];
    if (slot.lastUpdate == ctx.lastUpdateY)
      return slot.result;
    slot.lastUpdate = ctx.lastUpdateY;
    slot.result = computePreparedY(c, ctx);
    return slot.result;
  }
  case SurfaceConditionKind::VerticalGradient: {
    const int y = ctx.blockY;
    if (y <= c.resolvedTrueBelow)
      return true;
    if (y >= c.resolvedFalseAbove)
      return false;
    CondCacheEntry &slot = ctx.condCache[static_cast<std::size_t>(condIdx)];
    if (slot.lastUpdate == ctx.lastUpdateY)
      return slot.result;
    slot.lastUpdate = ctx.lastUpdateY;
    slot.result = computePreparedY(c, ctx);
    return slot.result;
  }
  case SurfaceConditionKind::Not:
    return c.innerNotIdx >= 0 ? !testPreparedCondition(conds, c.innerNotIdx, ctx)
                              : true;
  case SurfaceConditionKind::Biome:
  case SurfaceConditionKind::Temperature: {
    CondCacheEntry &slot = ctx.condCache[static_cast<std::size_t>(condIdx)];
    if (slot.lastUpdate == ctx.lastUpdateY)
      return slot.result;
    slot.lastUpdate = ctx.lastUpdateY;
    slot.result = computePreparedY(c, ctx);
    return slot.result;
  }
  case SurfaceConditionKind::NoiseThreshold:
  case SurfaceConditionKind::Steep: {
    CondCacheEntry &slot = ctx.condCache[static_cast<std::size_t>(condIdx)];
    if (slot.lastUpdate == ctx.lastUpdateXZ)
      return slot.result;
    slot.lastUpdate = ctx.lastUpdateXZ;
    slot.result = computePreparedXZ(c, ctx);
    return slot.result;
  }
  }
  return false;
}

std::uint32_t applyPreparedRule(const PreparedRuleNode *rules,
                                const PreparedCondNode *conds,
                                const int *seqChildren, int ruleIdx,
                                RuleEvalContext &ctx, int x, int y, int z) {
  for (;;) {
    const PreparedRuleNode &r = rules[ruleIdx];
    switch (r.kind) {
    case SurfaceRuleKind::Block:
      return r.blockId;
    case SurfaceRuleKind::Bandlands:
      return ctx.system.getBand(x, y, z).id();
    case SurfaceRuleKind::Condition:
      if (r.condIdx >= 0 && !testPreparedCondition(conds, r.condIdx, ctx))
        return kNoSurfaceBlock;
      if (r.thenRuleIdx < 0)
        return kNoSurfaceBlock;
      ruleIdx = r.thenRuleIdx;
      continue;
    case SurfaceRuleKind::Sequence: {
      const std::uint32_t end = r.seqStart + r.seqCount;
      for (std::uint32_t i = r.seqStart; i < end; ++i) {
        const std::uint32_t res = applyPreparedRule(
            rules, conds, seqChildren, seqChildren[i], ctx, x, y, z);
        if (res != kNoSurfaceBlock)
          return res;
      }
      return kNoSurfaceBlock;
    }
    }
    return kNoSurfaceBlock;
  }
}

} // namespace

struct SurfaceSystem::PreparedProgram {
  std::vector<PreparedCondNode> condNodes;
  std::vector<PreparedRuleNode> ruleNodes;
  std::vector<int> seqChildren;
  int rootRuleIdx = -1;
  bool usesAbovePreliminary = false;
  bool usesBiome = false;
  std::vector<std::vector<std::uint64_t>> uniqueBiomeMasks;
  SurfaceBiomeClasses biomeClasses;

  int internBiomeMask(const std::vector<std::uint64_t> &mask) {
    for (std::size_t i = 0; i < uniqueBiomeMasks.size(); ++i) {
      if (uniqueBiomeMasks[i] == mask)
        return static_cast<int>(i);
    }
    const int bit = static_cast<int>(uniqueBiomeMasks.size());
    uniqueBiomeMasks.push_back(mask);
    return bit;
  }

  int compileCond(const SurfaceConditionNode &node, RandomState &rs,
                  const WorldgenRegistries &reg, int genMinY, int genDepth) {
    const int idx = static_cast<int>(condNodes.size());
    condNodes.emplace_back();
    PreparedCondNode &dst = condNodes[static_cast<std::size_t>(idx)];
    dst.src = &node;
    dst.kind = node.kind;
    dst.minThreshold = node.minThreshold;
    dst.maxThreshold = node.maxThreshold;
    dst.surfaceDepthMultiplier = node.surfaceDepthMultiplier;
    dst.offset = node.offset;
    dst.secondaryDepthRange = node.secondaryDepthRange;
    dst.addStoneDepth = node.addStoneDepth;
    dst.addSurfaceDepth = node.addSurfaceDepth;
    dst.ceiling = node.ceiling;
    switch (node.kind) {
    case SurfaceConditionKind::Biome:
      usesBiome = true;
      reg.buildBiomeSelectorMask(node.biomes, dst.biomeMask);
      dst.biomeBit = internBiomeMask(dst.biomeMask);
      break;
    case SurfaceConditionKind::AbovePreliminarySurface:
      usesAbovePreliminary = true;
      break;
    case SurfaceConditionKind::NoiseThreshold:
      dst.noise = rs.getOrCreateNoise(node.noiseId);
      break;
    case SurfaceConditionKind::VerticalGradient:
      dst.resolvedTrueBelow = node.trueAtAndBelow.resolveY(genMinY, genDepth);
      dst.resolvedFalseAbove = node.falseAtAndAbove.resolveY(genMinY, genDepth);
      dst.randomFactory = rs.getOrCreateRandomFactory(node.randomName);
      break;
    case SurfaceConditionKind::YAbove:
      dst.resolvedAnchorY = node.anchor.resolveY(genMinY, genDepth);
      break;
    case SurfaceConditionKind::Not:
      if (node.target) {
        const int inner = compileCond(*node.target, rs, reg, genMinY, genDepth);
        condNodes[static_cast<std::size_t>(idx)].innerNotIdx = inner;
      }
      break;
    default:
      break;
    }
    return idx;
  }

  int compileRule(const SurfaceRuleNode &node, RandomState &rs,
                  const WorldgenRegistries &reg, int genMinY, int genDepth) {
    const int idx = static_cast<int>(ruleNodes.size());
    ruleNodes.emplace_back();
    ruleNodes[static_cast<std::size_t>(idx)].kind = node.kind;
    ruleNodes[static_cast<std::size_t>(idx)].blockId = node.blockState.id();
    switch (node.kind) {
    case SurfaceRuleKind::Sequence: {
      std::vector<int> kids;
      kids.reserve(node.sequence.size());
      for (const auto &child : node.sequence) {
        if (child)
          kids.push_back(compileRule(*child, rs, reg, genMinY, genDepth));
      }
      const std::uint32_t start = static_cast<std::uint32_t>(seqChildren.size());
      seqChildren.insert(seqChildren.end(), kids.begin(), kids.end());
      ruleNodes[static_cast<std::size_t>(idx)].seqStart = start;
      ruleNodes[static_cast<std::size_t>(idx)].seqCount =
          static_cast<std::uint32_t>(kids.size());
      break;
    }
    case SurfaceRuleKind::Condition: {
      const int cIdx =
          node.ifTrue ? compileCond(*node.ifTrue, rs, reg, genMinY, genDepth)
                      : -1;
      const int tIdx =
          node.thenRun ? compileRule(*node.thenRun, rs, reg, genMinY, genDepth)
                       : -1;
      ruleNodes[static_cast<std::size_t>(idx)].condIdx = cIdx;
      ruleNodes[static_cast<std::size_t>(idx)].thenRuleIdx = tIdx;
      break;
    }
    case SurfaceRuleKind::Bandlands:
    case SurfaceRuleKind::Block:
      break;
    }
    return idx;
  }

  TriBool resolveCondStatic(int condIdx, std::uint64_t biomeSetMask,
                            TriBool abovePrelim) const noexcept {
    if (condIdx < 0)
      return TriBool::True;
    const PreparedCondNode &c = condNodes[static_cast<std::size_t>(condIdx)];
    switch (c.kind) {
    case SurfaceConditionKind::AbovePreliminarySurface:
      return abovePrelim;
    case SurfaceConditionKind::Biome:
      if (c.biomeBit >= 0 && c.biomeBit < 64) {
        return ((biomeSetMask >> static_cast<unsigned>(c.biomeBit)) & 1ULL) != 0
                   ? TriBool::True
                   : TriBool::False;
      }
      return TriBool::Unknown;
    case SurfaceConditionKind::Not: {
      if (c.innerNotIdx < 0)
        return TriBool::True;
      const TriBool inner =
          resolveCondStatic(c.innerNotIdx, biomeSetMask, abovePrelim);
      if (inner == TriBool::True)
        return TriBool::False;
      if (inner == TriBool::False)
        return TriBool::True;
      return TriBool::Unknown;
    }
    default:
      return TriBool::Unknown;
    }
  }

  bool condUsesCeiling(int condIdx) const noexcept {
    if (condIdx < 0)
      return false;
    const PreparedCondNode &c = condNodes[static_cast<std::size_t>(condIdx)];
    if (c.kind == SurfaceConditionKind::StoneDepth)
      return c.ceiling;
    if (c.kind == SurfaceConditionKind::Not)
      return condUsesCeiling(c.innerNotIdx);
    return false;
  }

  int specializeRule(int ruleIdx, std::uint64_t biomeSetMask,
                     TriBool abovePrelim, bool &usesCeilingOut) {
    if (ruleIdx < 0)
      return -1;
    const PreparedRuleNode &r = ruleNodes[static_cast<std::size_t>(ruleIdx)];
    switch (r.kind) {
    case SurfaceRuleKind::Block:
    case SurfaceRuleKind::Bandlands: {
      const int outIdx = static_cast<int>(biomeClasses.specRuleNodes.size());
      biomeClasses.specRuleNodes.push_back(r);
      return outIdx;
    }
    case SurfaceRuleKind::Condition: {
      const TriBool cv = resolveCondStatic(r.condIdx, biomeSetMask, abovePrelim);
      if (cv == TriBool::False)
        return -1;
      if (cv == TriBool::True)
        return specializeRule(r.thenRuleIdx, biomeSetMask, abovePrelim,
                              usesCeilingOut);
      const int sub = specializeRule(r.thenRuleIdx, biomeSetMask, abovePrelim,
                                     usesCeilingOut);
      if (sub < 0)
        return -1;
      if (condUsesCeiling(r.condIdx))
        usesCeilingOut = true;
      const int outIdx = static_cast<int>(biomeClasses.specRuleNodes.size());
      PreparedRuleNode node{};
      node.kind = SurfaceRuleKind::Condition;
      node.condIdx = r.condIdx;
      node.thenRuleIdx = sub;
      biomeClasses.specRuleNodes.push_back(node);
      return outIdx;
    }
    case SurfaceRuleKind::Sequence: {
      std::vector<int> kids;
      kids.reserve(r.seqCount);
      const std::uint32_t end = r.seqStart + r.seqCount;
      for (std::uint32_t i = r.seqStart; i < end; ++i) {
        const int sub = specializeRule(seqChildren[i], biomeSetMask,
                                       abovePrelim, usesCeilingOut);
        if (sub < 0)
          continue;
        const PreparedRuleNode &subNode =
            biomeClasses.specRuleNodes[static_cast<std::size_t>(sub)];
        if (subNode.kind == SurfaceRuleKind::Sequence) {
          const std::uint32_t subEnd = subNode.seqStart + subNode.seqCount;
          for (std::uint32_t k = subNode.seqStart; k < subEnd; ++k) {
            const int gk = biomeClasses.specSeqChildren[k];
            kids.push_back(gk);
            const SurfaceRuleKind gkKind =
                biomeClasses.specRuleNodes[static_cast<std::size_t>(gk)].kind;
            if (gkKind == SurfaceRuleKind::Block ||
                gkKind == SurfaceRuleKind::Bandlands) {
              goto sequence_done;
            }
          }
        } else {
          kids.push_back(sub);
          if (subNode.kind == SurfaceRuleKind::Block ||
              subNode.kind == SurfaceRuleKind::Bandlands) {
            break;
          }
        }
      }
    sequence_done:
      if (kids.empty())
        return -1;
      if (kids.size() == 1)
        return kids[0];
      const std::uint32_t start =
          static_cast<std::uint32_t>(biomeClasses.specSeqChildren.size());
      biomeClasses.specSeqChildren.insert(biomeClasses.specSeqChildren.end(),
                                          kids.begin(), kids.end());
      const int outIdx = static_cast<int>(biomeClasses.specRuleNodes.size());
      PreparedRuleNode node{};
      node.kind = SurfaceRuleKind::Sequence;
      node.seqStart = start;
      node.seqCount = static_cast<std::uint32_t>(kids.size());
      biomeClasses.specRuleNodes.push_back(node);
      return outIdx;
    }
    }
    return -1;
  }

  TriBool resolveCondBelowPreliminary(int condIdx, int blockY,
                                      std::uint64_t biomeSetMask) const noexcept {
    if (condIdx < 0)
      return TriBool::True;
    const PreparedCondNode &c = condNodes[static_cast<std::size_t>(condIdx)];
    switch (c.kind) {
    case SurfaceConditionKind::AbovePreliminarySurface:
      return TriBool::False;
    case SurfaceConditionKind::Biome:
      if (c.biomeBit >= 0 && c.biomeBit < 64) {
        return ((biomeSetMask >> static_cast<unsigned>(c.biomeBit)) & 1ULL) != 0
                   ? TriBool::True
                   : TriBool::False;
      }
      return TriBool::Unknown;
    case SurfaceConditionKind::VerticalGradient:
      if (blockY <= c.resolvedTrueBelow)
        return TriBool::True;
      if (blockY >= c.resolvedFalseAbove)
        return TriBool::False;
      return TriBool::Unknown;
    case SurfaceConditionKind::YAbove:
      if (!c.addStoneDepth && c.surfaceDepthMultiplier == 0) {
        return blockY >= c.resolvedAnchorY ? TriBool::True : TriBool::False;
      }
      return TriBool::Unknown;
    case SurfaceConditionKind::Not: {
      if (c.innerNotIdx < 0)
        return TriBool::True;
      const TriBool inner =
          resolveCondBelowPreliminary(c.innerNotIdx, blockY, biomeSetMask);
      if (inner == TriBool::True)
        return TriBool::False;
      if (inner == TriBool::False)
        return TriBool::True;
      return TriBool::Unknown;
    }
    default:
      return TriBool::Unknown;
    }
  }

  PartialSurfaceOutcome
  resolveRuleBelowPreliminary(int ruleIdx, int blockY,
                              std::uint64_t biomeSetMask) const noexcept {
    if (ruleIdx < 0)
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Keep, 0};
    const PreparedRuleNode &r = ruleNodes[static_cast<std::size_t>(ruleIdx)];
    switch (r.kind) {
    case SurfaceRuleKind::Block:
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Place,
                                   r.blockId};
    case SurfaceRuleKind::Bandlands:
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
    case SurfaceRuleKind::Sequence: {
      const std::uint32_t end = r.seqStart + r.seqCount;
      for (std::uint32_t i = r.seqStart; i < end; ++i) {
        const PartialSurfaceOutcome out = resolveRuleBelowPreliminary(
            seqChildren[i], blockY, biomeSetMask);
        if (out.kind != PartialSurfaceOutcome::Kind::Keep)
          return out;
      }
      return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Keep, 0};
    }
    case SurfaceRuleKind::Condition: {
      const TriBool cv =
          resolveCondBelowPreliminary(r.condIdx, blockY, biomeSetMask);
      if (cv == TriBool::False)
        return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Keep, 0};
      const PartialSurfaceOutcome body =
          resolveRuleBelowPreliminary(r.thenRuleIdx, blockY, biomeSetMask);
      if (cv == TriBool::True)
        return body;
      return body.kind == PartialSurfaceOutcome::Kind::Keep
                 ? body
                 : PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate,
                                         0};
    }
    }
    return PartialSurfaceOutcome{PartialSurfaceOutcome::Kind::Evaluate, 0};
  }

  void buildBiomeClasses(const WorldgenRegistries &reg, int genMinY,
                         int genDepth) {
    const std::size_t biomeCount = reg.biomeCount();
    if (biomeCount == 0 || uniqueBiomeMasks.size() > 64u || genDepth <= 0)
      return;

    struct ClassKey {
      std::uint64_t mask = 0;
      std::uint32_t tempBits = 0;
      bool frozen = false;
      bool operator==(const ClassKey &) const = default;
    };
    struct ClassKeyHash {
      std::size_t operator()(const ClassKey &k) const noexcept {
        std::uint64_t h = k.mask ^ (static_cast<std::uint64_t>(k.tempBits) << 1);
        if (k.frozen)
          h ^= 0x9E3779B97F4A7C15ULL;
        h ^= h >> 33;
        h *= 0xFF51AFD7ED558CCDULL;
        h ^= h >> 33;
        return static_cast<std::size_t>(h);
      }
    };

    std::unordered_map<ClassKey, std::uint16_t, ClassKeyHash> classMap;
    std::vector<std::uint64_t> classMasks;
    biomeClasses.classOfBiome.assign(biomeCount,
                                     SurfaceBiomeClasses::kInvalidClass);
    const BiomeClimateProperties defaultClim{};

    for (std::size_t bid = 0; bid < biomeCount; ++bid) {
      std::uint64_t mask = 0;
      for (std::size_t b = 0; b < uniqueBiomeMasks.size(); ++b) {
        if (WorldgenRegistries::biomeMatchesMask(
                static_cast<std::uint16_t>(bid), uniqueBiomeMasks[b])) {
          mask |= (1ULL << b);
        }
      }
      const BiomeClimateProperties *clim =
          reg.biomeClimateById(static_cast<std::uint16_t>(bid));
      const BiomeClimateProperties &props = clim ? *clim : defaultClim;
      const ClassKey key{
          mask,
          std::bit_cast<std::uint32_t>(props.temperature),
          props.temperatureModifier == BiomeTemperatureModifier::Frozen,
      };
      auto [it, inserted] = classMap.emplace(
          key, static_cast<std::uint16_t>(classMasks.size()));
      if (inserted)
        classMasks.push_back(mask);
      biomeClasses.classOfBiome[bid] = it->second;
    }

    biomeClasses.minY = genMinY;
    biomeClasses.height = genDepth;
    if (rootRuleIdx >= 0) {
      biomeClasses.specRootAbove.assign(classMasks.size(), -1);
      biomeClasses.specRootBelow.assign(classMasks.size(), -1);
      biomeClasses.specUsesCeilingAbove.assign(classMasks.size(), 0);
      biomeClasses.specUsesCeilingBelow.assign(classMasks.size(), 0);
      for (std::size_t ci = 0; ci < classMasks.size(); ++ci) {
        const std::uint64_t mask = classMasks[ci];
        bool ceilAbove = false;
        biomeClasses.specRootAbove[ci] = specializeRule(
            rootRuleIdx, mask,
            usesAbovePreliminary ? TriBool::True : TriBool::Unknown, ceilAbove);
        biomeClasses.specUsesCeilingAbove[ci] = ceilAbove ? 1 : 0;
        if (usesAbovePreliminary) {
          bool ceilBelow = false;
          biomeClasses.specRootBelow[ci] =
              specializeRule(rootRuleIdx, mask, TriBool::False, ceilBelow);
          biomeClasses.specUsesCeilingBelow[ci] = ceilBelow ? 1 : 0;
        } else {
          biomeClasses.specRootBelow[ci] = biomeClasses.specRootAbove[ci];
          biomeClasses.specUsesCeilingBelow[ci] =
              biomeClasses.specUsesCeilingAbove[ci];
        }
      }
      biomeClasses.hasSpecialized = true;
    }
    if (usesAbovePreliminary && rootRuleIdx >= 0) {
      biomeClasses.belowPreliminary.resize(
          classMasks.size() * static_cast<std::size_t>(genDepth));
      for (std::size_t ci = 0; ci < classMasks.size(); ++ci) {
        const std::uint64_t mask = classMasks[ci];
        const std::size_t base = ci * static_cast<std::size_t>(genDepth);
        for (int dy = 0; dy < genDepth; ++dy) {
          biomeClasses.belowPreliminary[base + static_cast<std::size_t>(dy)] =
              resolveRuleBelowPreliminary(rootRuleIdx, genMinY + dy, mask);
        }
      }
      biomeClasses.hasBelowPreliminary = true;
    }
  }
};

namespace surface_rules {

SurfaceConditionSourcePtr biome(std::vector<std::string> biomes) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::Biome;
  n->biomes = std::move(biomes);
  return n;
}

SurfaceConditionSourcePtr noiseThreshold(std::string noiseId, double minThresh,
                                         double maxThresh) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::NoiseThreshold;
  n->noiseId = std::move(noiseId);
  n->minThreshold = minThresh;
  n->maxThreshold = maxThresh;
  return n;
}

SurfaceConditionSourcePtr verticalGradient(std::string randomName,
                                           VerticalAnchor trueAtAndBelow,
                                           VerticalAnchor falseAtAndAbove) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::VerticalGradient;
  n->randomName = std::move(randomName);
  n->trueAtAndBelow = trueAtAndBelow;
  n->falseAtAndAbove = falseAtAndAbove;
  return n;
}

SurfaceConditionSourcePtr yAbove(VerticalAnchor anchor,
                                 int surfaceDepthMultiplier,
                                 bool addStoneDepth) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::YAbove;
  n->anchor = anchor;
  n->surfaceDepthMultiplier = surfaceDepthMultiplier;
  n->addStoneDepth = addStoneDepth;
  return n;
}

SurfaceConditionSourcePtr water(int offset, int surfaceDepthMultiplier,
                                bool addStoneDepth) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::Water;
  n->offset = offset;
  n->surfaceDepthMultiplier = surfaceDepthMultiplier;
  n->addStoneDepth = addStoneDepth;
  return n;
}

SurfaceConditionSourcePtr temperature() {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::Temperature;
  return n;
}

SurfaceConditionSourcePtr steep() {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::Steep;
  return n;
}

SurfaceConditionSourcePtr hole() {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::Hole;
  return n;
}

SurfaceConditionSourcePtr abovePreliminarySurface() {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::AbovePreliminarySurface;
  return n;
}

SurfaceConditionSourcePtr stoneDepth(int offset, bool addSurfaceDepth,
                                     int secondaryDepthRange, bool ceiling) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::StoneDepth;
  n->offset = offset;
  n->addSurfaceDepth = addSurfaceDepth;
  n->secondaryDepthRange = secondaryDepthRange;
  n->ceiling = ceiling;
  return n;
}

SurfaceConditionSourcePtr invert(SurfaceConditionSourcePtr target) {
  auto n = std::make_shared<SurfaceConditionNode>();
  n->kind = SurfaceConditionKind::Not;
  n->target = std::move(target);
  return n;
}

SurfaceRuleSourcePtr bandlands() {
  auto n = std::make_shared<SurfaceRuleNode>();
  n->kind = SurfaceRuleKind::Bandlands;
  return n;
}

SurfaceRuleSourcePtr block(BlockState state) {
  auto n = std::make_shared<SurfaceRuleNode>();
  n->kind = SurfaceRuleKind::Block;
  n->blockState = state;
  return n;
}

SurfaceRuleSourcePtr sequence(std::vector<SurfaceRuleSourcePtr> rules) {
  if (rules.size() == 1)
    return rules.front();
  auto n = std::make_shared<SurfaceRuleNode>();
  n->kind = SurfaceRuleKind::Sequence;
  n->sequence = std::move(rules);
  return n;
}

SurfaceRuleSourcePtr condition(SurfaceConditionSourcePtr ifTrue,
                               SurfaceRuleSourcePtr thenRun) {
  auto n = std::make_shared<SurfaceRuleNode>();
  n->kind = SurfaceRuleKind::Condition;
  n->ifTrue = std::move(ifTrue);
  n->thenRun = std::move(thenRun);
  return n;
}

} // namespace surface_rules

SurfaceSystem::SurfaceSystem(RandomState &randomState, BlockState defaultBlock,
                             int seaLevel,
                             const PositionalRandomFactory &noiseRandom)
    : defaultBlock_(defaultBlock), seaLevel_(seaLevel),
      noiseRandom_(noiseRandom),
      programMutex_(std::make_unique<std::mutex>()) {
  clayBandsOffsetNoise_ =
      randomState.getOrCreateNoise("minecraft:clay_bands_offset");
  AnyRandomSource bandsRng = noiseRandom_.fromHashOf("minecraft:clay_bands");
  clayBands_ = generateClayBands(bandsRng);
  surfaceNoise_ = randomState.getOrCreateNoise("minecraft:surface");
  surfaceSecondaryNoise_ =
      randomState.getOrCreateNoise("minecraft:surface_secondary");
  badlandsPillarNoise_ =
      randomState.getOrCreateNoise("minecraft:badlands_pillar");
  badlandsPillarRoofNoise_ =
      randomState.getOrCreateNoise("minecraft:badlands_pillar_roof");
  badlandsSurfaceNoise_ =
      randomState.getOrCreateNoise("minecraft:badlands_surface");
  icebergPillarNoise_ = randomState.getOrCreateNoise("minecraft:iceberg_pillar");
  icebergPillarRoofNoise_ =
      randomState.getOrCreateNoise("minecraft:iceberg_pillar_roof");
  icebergSurfaceNoise_ =
      randomState.getOrCreateNoise("minecraft:iceberg_surface");
}

int SurfaceSystem::getSurfaceDepth(int blockX, int blockZ) const {
  const double noiseVal = surfaceNoise_->getValueXZ(
      static_cast<double>(blockX), static_cast<double>(blockZ));
  AnyRandomSource rng = noiseRandom_.at(blockX, 0, blockZ);
  return static_cast<int>(noiseVal * 2.75 + 3.0 + rng.nextDouble() * 0.25);
}

double SurfaceSystem::getSurfaceSecondary(int blockX, int blockZ) const {
  return surfaceSecondaryNoise_->getValueXZ(static_cast<double>(blockX),
                                            static_cast<double>(blockZ));
}

BlockState SurfaceSystem::getBand(int worldX, int y, int worldZ) const {
  const int offset = static_cast<int>(std::llround(
      clayBandsOffsetNoise_->getValueXZ(static_cast<double>(worldX),
                                        static_cast<double>(worldZ)) *
      4.0));
  const int raw = y + offset + 192;
  const int mod = raw % 192;
  return clayBands_[static_cast<std::size_t>(mod < 0 ? mod + 192 : mod)];
}

void SurfaceSystem::erodedBadlandsExtension(ProtoChunk &chunk, int blockX,
                                            int blockZ, int height) const {
  const double pillarBuffer = std::min(
      std::abs(badlandsSurfaceNoise_->getValueXZ(static_cast<double>(blockX),
                                                 static_cast<double>(blockZ)) *
               8.25),
      badlandsPillarNoise_->getValueXZ(static_cast<double>(blockX) * 0.2,
                                       static_cast<double>(blockZ) * 0.2) *
          15.0);
  if (pillarBuffer <= 0.0)
    return;

  const double pillarFloor = std::abs(
      badlandsPillarRoofNoise_->getValueXZ(static_cast<double>(blockX) * 0.75,
                                           static_cast<double>(blockZ) * 0.75) *
      1.5);
  const double extensionTop =
      64.0 + std::min(pillarBuffer * pillarBuffer * 2.5,
                      std::ceil(pillarFloor * 50.0) + 24.0);
  const int startY = floorInt(extensionTop);
  if (height > startY)
    return;

  for (int y = startY; y >= chunk.minY(); --y) {
    const BlockState oldState = chunk.getBlockState(blockX, y, blockZ);
    if (oldState.sameBlock(defaultBlock_))
      break;
    if (oldState.is(Blocks::WATER))
      return;
  }
  for (int y = startY;
       y >= chunk.minY() && chunk.getBlockState(blockX, y, blockZ).isAir();
       --y) {
    chunk.setBlockState(blockX, y, blockZ, defaultBlock_, 3);
  }
}

void SurfaceSystem::frozenOceanExtension(
    int minSurfaceLevel, const BiomeClimateProperties &biomeClimate,
    ProtoChunk &chunk, int blockX, int blockZ, int height) const {
  const double iceberg = std::min(
      std::abs(icebergSurfaceNoise_->getValueXZ(static_cast<double>(blockX),
                                                static_cast<double>(blockZ)) *
               8.25),
      icebergPillarNoise_->getValueXZ(static_cast<double>(blockX) * 1.28,
                                      static_cast<double>(blockZ) * 1.28) *
          15.0);
  if (iceberg <= 1.8)
    return;

  const double icebergRoof = std::abs(
      icebergPillarRoofNoise_->getValueXZ(static_cast<double>(blockX) * 1.17,
                                          static_cast<double>(blockZ) * 1.17) *
      1.5);
  double top =
      std::min(iceberg * iceberg * 1.2, std::ceil(icebergRoof * 40.0) + 14.0);
  if (biomeClimate.shouldMeltFrozenOceanIcebergSlightly(blockX, seaLevel_,
                                                       blockZ, seaLevel_)) {
    top -= 2.0;
  }

  double extensionBottom;
  if (top > 2.0) {
    extensionBottom = static_cast<double>(seaLevel_) - top - 7.0;
    top += static_cast<double>(seaLevel_);
  } else {
    top = 0.0;
    extensionBottom = 0.0;
  }

  const double extensionTop = top;
  AnyRandomSource rng = noiseRandom_.at(blockX, 0, blockZ);
  const int maxSnowDepth = 2 + rng.nextInt(4);
  const int minSnowHeight = seaLevel_ + 18 + rng.nextInt(10);
  int snowDepth = 0;

  const BlockState packedIce = stateFromNameOrDefault("minecraft:packed_ice");
  const BlockState snowBlock = stateFromNameOrDefault("minecraft:snow_block");

  for (int y = std::max(height, static_cast<int>(top) + 1); y >= minSurfaceLevel;
       --y) {
    const BlockState cur = chunk.getBlockState(blockX, y, blockZ);
    if ((cur.isAir() && y < static_cast<int>(extensionTop) &&
         rng.nextDouble() > 0.01) ||
        (cur.is(Blocks::WATER) &&
         y > static_cast<int>(extensionBottom) && y < seaLevel_ &&
         extensionBottom != 0.0 && rng.nextDouble() > 0.15)) {
      if (snowDepth <= maxSnowDepth && y > minSnowHeight) {
        chunk.setBlockState(blockX, y, blockZ, snowBlock, 3);
        ++snowDepth;
      } else {
        chunk.setBlockState(blockX, y, blockZ, packedIce, 3);
      }
    }
  }
}

std::shared_ptr<const SurfaceSystem::PreparedProgram>
SurfaceSystem::getOrCompileProgram(
    RandomState &randomState, const WorldgenRegistries &registries, int genMinY,
    int genDepth, const SurfaceRuleSourcePtr &ruleSource) const {
  const ProgramCacheKey key{ruleSource.get(), &registries, genMinY, genDepth};
  std::lock_guard<std::mutex> lock(*programMutex_);
  for (const auto &entry : cachedPrograms_) {
    if (entry.key == key)
      return entry.program;
  }
  auto prog = std::make_shared<PreparedProgram>();
  prog->rootRuleIdx =
      prog->compileRule(*ruleSource, randomState, registries, genMinY, genDepth);
  prog->buildBiomeClasses(registries, genMinY, genDepth);
  cachedPrograms_.push_back(CachedProgramEntry{key, prog});
  return prog;
}

void SurfaceSystem::buildSurface(
    RandomState &randomState, const BiomeManager &biomeManager,
    const BiomeManager::NoiseBiomeReader &noiseBiomeReader,
    const WorldgenRegistries &registries, bool useLegacyRandom, int genMinY,
    int genDepth, ProtoChunk &chunk, NoiseChunk &noiseChunk,
    const SurfaceRuleSourcePtr &ruleSource) const {
  if (!ruleSource)
    return;

  const auto program = getOrCompileProgram(randomState, registries, genMinY,
                                           genDepth, ruleSource);
  const int minBlockX = chunk.pos().x * 16;
  const int minBlockZ = chunk.pos().z * 16;
  RuleEvalContext ctx(*this, randomState, chunk, noiseChunk, biomeManager,
                      noiseBiomeReader, registries, genMinY, genDepth,
                      program->condNodes.size());

  SurfaceQuartBiomes quartBiomes;
  const bool useFastBiomes = quartBiomes.init(
      chunk, registries, noiseBiomeReader,
      program->biomeClasses.classOfBiome.empty() ? nullptr
                                                 : &program->biomeClasses);

  const std::uint16_t erodedBadlandsId =
      registries.findBiomeId("minecraft:eroded_badlands");
  const std::uint16_t frozenOceanId =
      registries.findBiomeId("minecraft:frozen_ocean");
  const std::uint16_t deepFrozenOceanId =
      registries.findBiomeId("minecraft:deep_frozen_ocean");

  const BlockState::Id defaultId = defaultBlock_.id();
  const bool defaultIsStone =
      !defaultBlock_.isAir() && !blockStateHasFluid(defaultId);
  const auto &biomeClasses = program->biomeClasses;
  const bool usesAbovePrelim = program->usesAbovePreliminary;
  const bool hasBelowPrelim = useFastBiomes && biomeClasses.hasBelowPreliminary;
  const bool hasSpecialized = useFastBiomes && biomeClasses.hasSpecialized;
  const PreparedCondNode *condsPtr = program->condNodes.data();
  const PreparedRuleNode *rulesPtr = program->ruleNodes.data();
  const int *seqPtr = program->seqChildren.data();
  const PreparedRuleNode *specRulesPtr = biomeClasses.specRuleNodes.data();
  const int *specSeqPtr = biomeClasses.specSeqChildren.data();
  const int endY = chunk.minY();
  const int chunkHeight = chunk.height();
  const int chunkMaxY = chunk.maxY();

  std::array<int, 256> surfH{};
  chunk.snapshotHeightmap(HeightmapType::WorldSurfaceWG, surfH);
  ctx.surfaceHeights = &surfH;

  std::array<BlockState::Id, 512> colStack{};
  std::vector<BlockState::Id> colHeap;
  BlockState::Id *colBuf = colStack.data();
  if (chunkHeight > static_cast<int>(colStack.size())) {
    colHeap.resize(static_cast<std::size_t>(chunkHeight));
    colBuf = colHeap.data();
  }
  std::vector<std::pair<int, BlockState::Id>> pendingWrites;
  pendingWrites.reserve(128);

  for (int x = 0; x < 16; ++x) {
    for (int z = 0; z < 16; ++z) {
      const int blockX = minBlockX + x;
      const int blockZ = minBlockZ + z;
      const std::size_t colIdx = static_cast<std::size_t>((z << 4) | x);
      const int startingHeight = surfH[colIdx] + 1;

      std::optional<FuzzedBiomeColumn> fuzzedCol;
      std::string_view surfaceBiome;
      std::uint16_t surfaceBiomeId = WorldgenRegistries::kInvalidBiomeId;
      if (useFastBiomes) {
        fuzzedCol.emplace(quartBiomes, biomeManager.biomeZoomSeed(), blockX,
                          blockZ);
        ctx.fuzzedCol = &*fuzzedCol;
        surfaceBiomeId = fuzzedCol->get(useLegacyRandom ? 0 : startingHeight);
        if (surfaceBiomeId != WorldgenRegistries::kInvalidBiomeId) {
          surfaceBiome = registries.biomeName(surfaceBiomeId);
        } else {
          surfaceBiome = biomeManager.getBiome(
              blockX, useLegacyRandom ? 0 : startingHeight, blockZ,
              noiseBiomeReader);
        }
      } else {
        ctx.fuzzedCol = nullptr;
        surfaceBiome = biomeManager.getBiome(
            blockX, useLegacyRandom ? 0 : startingHeight, blockZ,
            noiseBiomeReader);
        surfaceBiomeId = registries.findBiomeId(surfaceBiome);
      }

      if ((erodedBadlandsId != WorldgenRegistries::kInvalidBiomeId &&
           surfaceBiomeId == erodedBadlandsId) ||
          surfaceBiome == "minecraft:eroded_badlands") {
        erodedBadlandsExtension(chunk, blockX, blockZ, startingHeight);
        surfH[colIdx] = chunk.getHeight(HeightmapType::WorldSurfaceWG, x, z);
      }

      const int height = surfH[colIdx] + 1;
      const int scanTop = std::min(height, chunkMaxY - 1);

      // Snapshot the column [endY .. scanTop] once straight from sections.
      if (scanTop >= endY) {
        const int topSecIdx = chunk.sectionIndex(scanTop);
        const int colXzOff = (z << 4) | x;
        for (int s = 0; s <= topSecIdx; ++s) {
          const ProtoChunkSection &sec = chunk.section(s);
          const int secBaseRel = s << 4;
          const int maxLy = (s == topSecIdx) ? (scanTop & 15) : 15;
          if (sec.hasOnlyAir()) {
            std::fill_n(colBuf + secBaseRel, static_cast<std::size_t>(maxLy + 1),
                        BlockState::Id{0});
          } else if (const SectionStorage *st = sec.storagePtr()) {
            if constexpr (std::endian::native == std::endian::little) {
              if (st->bits == 8) [[likely]] {
                const auto *bytes =
                    reinterpret_cast<const std::uint8_t *>(st->wordsPtr);
                const BlockState::Id *pal = st->palettePtr;
                for (int ly = 0; ly <= maxLy; ++ly) {
                  colBuf[secBaseRel + ly] =
                      pal[bytes[static_cast<std::size_t>((ly << 8) | colXzOff)]];
                }
                continue;
              }
            }
            for (int ly = 0; ly <= maxLy; ++ly) {
              colBuf[secBaseRel + ly] =
                  st->stateAt(static_cast<std::size_t>((ly << 8) | colXzOff));
            }
          } else {
            std::fill_n(colBuf + secBaseRel, static_cast<std::size_t>(maxLy + 1),
                        sec.singleValue());
          }
        }
      }

      ctx.updateXZ(blockX, blockZ);
      const int colMinSurfaceLevel =
          (hasBelowPrelim || (hasSpecialized && usesAbovePrelim))
              ? ctx.getMinSurfaceLevel()
              : std::numeric_limits<int>::min();
      int stoneAboveDepth = 0;
      int waterHeight = std::numeric_limits<int>::min();
      int nextCeilingStoneY = std::numeric_limits<int>::max();
      pendingWrites.clear();

      for (int y = scanTop; y >= endY; --y) {
        const BlockState::Id oldId = colBuf[y - endY];
        if (defaultIsStone && oldId == defaultId) {
          ++stoneAboveDepth;
          const bool isBelowPrelim = usesAbovePrelim && y < colMinSurfaceLevel;
          if (hasBelowPrelim && isBelowPrelim) {
            const PartialSurfaceOutcome out =
                fuzzedCol->belowPreliminaryOutcome(y);
            if (out.kind == PartialSurfaceOutcome::Kind::Keep) {
              continue;
            }
            if (out.kind == PartialSurfaceOutcome::Kind::Place) {
              if (out.blockId != defaultId)
                pendingWrites.emplace_back(y, out.blockId);
              continue;
            }
          }

          if (hasSpecialized) [[likely]] {
            std::uint16_t bid = WorldgenRegistries::kInvalidBiomeId;
            const std::uint16_t cid = fuzzedCol->resolveClassForSurfaceRule(y, bid);
            if (cid != SurfaceBiomeClasses::kInvalidClass) [[likely]] {
              const int specRoot = isBelowPrelim
                                       ? biomeClasses.specRootBelow[cid]
                                       : biomeClasses.specRootAbove[cid];
              if (specRoot < 0)
                continue;
              int stoneBelowDepth = 1;
              const bool needCeil =
                  (isBelowPrelim ? biomeClasses.specUsesCeilingBelow[cid]
                                 : biomeClasses.specUsesCeilingAbove[cid]) != 0;
              if (needCeil) {
                if (nextCeilingStoneY >= y) {
                  nextCeilingStoneY = endY;
                  for (int lookaheadY = y - 1; lookaheadY >= endY; --lookaheadY) {
                    const BlockState::Id laId = colBuf[lookaheadY - endY];
                    if (laId != defaultId) {
                      const std::uint8_t fl = blockStateFastFlags(laId);
                      if ((fl & tuff::detail::kStateFlagNonAir) == 0 ||
                          (fl & tuff::detail::kStateFlagHasFluid) != 0) {
                        nextCeilingStoneY = lookaheadY + 1;
                        break;
                      }
                    }
                  }
                }
                stoneBelowDepth = y - nextCeilingStoneY + 1;
              }
              ctx.updateYWithBiome(stoneAboveDepth, stoneBelowDepth, waterHeight,
                                   y, bid);
              const std::uint32_t newId = applyPreparedRule(
                  specRulesPtr, condsPtr, specSeqPtr, specRoot, ctx, blockX, y,
                  blockZ);
              if (newId != kNoSurfaceBlock && newId != defaultId)
                pendingWrites.emplace_back(y, newId);
              continue;
            }
          }

          if (nextCeilingStoneY >= y) {
            nextCeilingStoneY = endY;
            for (int lookaheadY = y - 1; lookaheadY >= endY; --lookaheadY) {
              const BlockState::Id laId = colBuf[lookaheadY - endY];
              if (laId != defaultId) {
                const std::uint8_t fl = blockStateFastFlags(laId);
                if ((fl & tuff::detail::kStateFlagNonAir) == 0 ||
                    (fl & tuff::detail::kStateFlagHasFluid) != 0) {
                  nextCeilingStoneY = lookaheadY + 1;
                  break;
                }
              }
            }
          }
          const int stoneBelowDepth = y - nextCeilingStoneY + 1;
          ctx.updateY(stoneAboveDepth, stoneBelowDepth, waterHeight, blockX, y,
                      blockZ);
          if (program->rootRuleIdx >= 0) {
            const std::uint32_t newId = applyPreparedRule(
                rulesPtr, condsPtr, seqPtr, program->rootRuleIdx, ctx, blockX,
                y, blockZ);
            if (newId != kNoSurfaceBlock && newId != defaultId)
              pendingWrites.emplace_back(y, newId);
          }
          continue;
        }

        const std::uint8_t oldFlags = blockStateFastFlags(oldId);
        if ((oldFlags & tuff::detail::kStateFlagNonAir) == 0) {
          stoneAboveDepth = 0;
          waterHeight = std::numeric_limits<int>::min();
        } else if ((oldFlags & tuff::detail::kStateFlagHasFluid) != 0) {
          if (waterHeight == std::numeric_limits<int>::min())
            waterHeight = y + 1;
        } else {
          ++stoneAboveDepth;
          if (oldId == defaultId && program->rootRuleIdx >= 0) {
            if (nextCeilingStoneY >= y) {
              nextCeilingStoneY = endY;
              for (int lookaheadY = y - 1; lookaheadY >= endY; --lookaheadY) {
                const BlockState::Id laId = colBuf[lookaheadY - endY];
                const std::uint8_t fl = blockStateFastFlags(laId);
                if ((fl & tuff::detail::kStateFlagNonAir) == 0 ||
                    (fl & tuff::detail::kStateFlagHasFluid) != 0) {
                  nextCeilingStoneY = lookaheadY + 1;
                  break;
                }
              }
            }
            const int stoneBelowDepth = y - nextCeilingStoneY + 1;
            ctx.updateY(stoneAboveDepth, stoneBelowDepth, waterHeight, blockX, y,
                        blockZ);
            const std::uint32_t newId = applyPreparedRule(
                rulesPtr, condsPtr, seqPtr, program->rootRuleIdx, ctx, blockX,
                y, blockZ);
            if (newId != kNoSurfaceBlock && newId != oldId)
              pendingWrites.emplace_back(y, newId);
          }
        }
      }

      if (!pendingWrites.empty()) {
        int lastSecIdx = -1;
        ProtoChunkSection *sec = nullptr;
        const int colXzOff = (z << 4) | x;
        const std::uint8_t createdHm = chunk.createdHeightmapMask();
        bool surfHChanged = false;
        for (const auto &[wy, newId] : pendingWrites) {
          const int secIdx = chunk.sectionIndex(wy);
          if (secIdx != lastSecIdx) {
            lastSecIdx = secIdx;
            sec = &chunk.section(secIdx);
          }
          sec->set(((wy & 15) << 8) | colXzOff, newId, false, chunk.resizeMutex);
          const std::uint8_t newFlags = blockStateFastFlags(newId);
          if ((newFlags & tuff::detail::kStateFlagHasFluid) != 0)
            chunk.markPosForPostprocessing(blockX, wy, blockZ);
          if (createdHm != 0) {
            const std::uint8_t oldHm =
                blockStateFastFlags(colBuf[wy - endY]) &
                tuff::detail::kStateFlagHeightmapMask;
            const std::uint8_t newHm = newFlags & tuff::detail::kStateFlagHeightmapMask;
            const std::uint8_t diffHm =
                static_cast<std::uint8_t>((oldHm ^ newHm) & createdHm);
            if (diffHm != 0) {
              chunk.updateHeightmapsOnBlockChange(x, wy, z, newHm, diffHm);
              if ((diffHm & 1u) != 0)
                surfHChanged = true;
            }
          }
        }
        chunk.bumpBlockMutationSeq();
        if (surfHChanged)
          surfH[colIdx] = chunk.getHeight(HeightmapType::WorldSurfaceWG, x, z);
      }

      const bool isFrozenOcean =
          (surfaceBiomeId != WorldgenRegistries::kInvalidBiomeId)
              ? (surfaceBiomeId == frozenOceanId ||
                 surfaceBiomeId == deepFrozenOceanId)
              : (surfaceBiome == "minecraft:frozen_ocean" ||
                 surfaceBiome == "minecraft:deep_frozen_ocean");
      if (isFrozenOcean) {
        const BiomeClimateProperties *clim =
            surfaceBiomeId != WorldgenRegistries::kInvalidBiomeId
                ? registries.biomeClimateById(surfaceBiomeId)
                : registries.findBiomeClimate(surfaceBiome);
        const BiomeClimateProperties def{};
        frozenOceanExtension(ctx.getMinSurfaceLevel(), clim ? *clim : def,
                             chunk, blockX, blockZ, startingHeight);
        surfH[colIdx] = chunk.getHeight(HeightmapType::WorldSurfaceWG, x, z);
      }
    }
  }
}

std::optional<BlockState> SurfaceSystem::topMaterial(
    RandomState &randomState, const BiomeManager &biomeManager,
    const BiomeManager::NoiseBiomeReader &noiseBiomeReader,
    const WorldgenRegistries &registries, int genMinY, int genDepth,
    ProtoChunk &chunk, NoiseChunk &noiseChunk,
    const SurfaceRuleSourcePtr &ruleSource, int blockX, int blockY, int blockZ,
    bool underFluid) const {
  if (!ruleSource)
    return std::nullopt;
  const auto program = getOrCompileProgram(randomState, registries, genMinY,
                                           genDepth, ruleSource);
  if (program->rootRuleIdx < 0)
    return std::nullopt;
  RuleEvalContext ctx(*this, randomState, chunk, noiseChunk, biomeManager,
                      noiseBiomeReader, registries, genMinY, genDepth,
                      program->condNodes.size());
  ctx.updateXZ(blockX, blockZ);
  ctx.updateY(1, 1,
              underFluid ? blockY + 1 : std::numeric_limits<int>::min(),
              blockX, blockY, blockZ);
  const std::uint32_t res = applyPreparedRule(
      program->ruleNodes.data(), program->condNodes.data(),
      program->seqChildren.data(), program->rootRuleIdx, ctx, blockX, blockY,
      blockZ);
  if (res == kNoSurfaceBlock)
    return std::nullopt;
  return BlockState::fromId(res);
}

} // namespace tuff::worldgen
