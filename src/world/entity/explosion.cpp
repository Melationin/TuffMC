#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/entity/projectile/fireballs.hpp"
#include "tuff/world/entity/item/primed_tnt.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "world/entity/internal.hpp"
#include "tuff/world/block/random_tick.hpp"
#include "tuff/world/chunk/local_section_cache.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table.hpp"

#include <bit>
#include <memory>
#include <type_traits>
#include <typeinfo>

namespace tuff {

// `ServerExplosion.calculateExplodedPositions` 的逐方块探测记忆化缓存：
// 爆炸射线壳层会反复穿过同一批方块坐标；缓存跨多次爆炸复用，并以递增的代次戳 `generation` 替代每次清零全表。
// 使用按递归深度索引的帧栈，防止 MinecartTNT 等在 hurtEntities / interactWithBlocks 期间同步链式引爆重入时覆写外层 `targets`。
struct ExplosionWorkspace {
  struct CacheEntry {
    std::uint64_t key = 0;
    std::uint32_t generation = 0;
    float resistance = 0.0f;
    std::uint32_t stateId = 0;
    bool fluid = false;
    bool hasResistance = false;
    bool loaded = false;
  };
  static constexpr std::size_t kCacheSize = 512;
  static constexpr std::size_t kFlatCells = 16u * 16u * 16u;
  struct FlatEntry {
    std::uint32_t generation = 0;
    std::uint32_t stateId = 0;
    float resistance = 0.0f;
    std::uint8_t flags = 0; // bit0=loaded, bit1=hasResistance, bit2=fluid
  };
  struct Frame {
    std::array<CacheEntry, kCacheSize> cache{};
    std::array<FlatEntry, kFlatCells> flatCache{};
    std::uint32_t generation = 0;
    // 复用爆炸目标位置暂存缓冲区，在多次爆炸之间保留已分配容量。
    std::vector<Pos> targets;
  };
  Frame rootFrame;
  std::vector<std::unique_ptr<Frame>> nestedFrames;
  std::size_t activeDepth = 0;

  Frame &acquireFrame() {
    const std::size_t depth = activeDepth++;
    if (depth == 0)
      return rootFrame;
    const std::size_t nestedIndex = depth - 1;
    if (nestedIndex >= nestedFrames.size())
      nestedFrames.resize(nestedIndex + 1);
    if (!nestedFrames[nestedIndex])
      nestedFrames[nestedIndex] = std::make_unique<Frame>();
    return *nestedFrames[nestedIndex];
  }

  void releaseFrame() noexcept {
    if (activeDepth > 0)
      --activeDepth;
  }
};

void World::ExplosionWorkspaceDeleter::operator()(
    ExplosionWorkspace *p) const noexcept {
  delete p;
}

namespace {
LivingEntity *indirectExplosionSource(World &world, Entity *source) {
  if (!source)
    return nullptr;
  if (auto *tnt = dynamic_cast<PrimedTnt *>(source))
    return tnt->getOwner(world);
  if (auto *living = dynamic_cast<LivingEntity *>(source))
    return living;
  if (auto *proj = dynamic_cast<Projectile *>(source))
    return dynamic_cast<LivingEntity *>(proj->getOwner(world));
  return nullptr;
}
inline bool isContextualCollisionBlock(const BlockState &state) noexcept {
  return blockShapeBehaviours(state.block()).getCollisionShape != nullptr;
}
inline std::uint8_t classifyBlock2Bit(BlockState::Id stateId) noexcept {
  if (stateId == 0)
    return 0;
  const BlockState state = BlockState::fromId(stateId);
  if (isContextualCollisionBlock(state))
    return 2;
  const BlockCollisionKind kind = stateCollisionKindId(stateId);
  if (kind == BlockCollisionKind::FullCube)
    return 3;
  if (kind == BlockCollisionKind::Empty)
    return state.isAir() ? 0 : 1;
  return 2;
}

// 仅用于 radius <= 4.0f 爆炸的 2-bit 局部方块粗分类缓存（栈上 4.5 KB，零堆分配，不污染 World）：
// 0 = 空气, 1 = 无碰撞但非空（花/草/水/红石线等）, 2 = 不完整/动态方块, 3 = 完整方块。
// 每条 X 行（24 格 × 2 bit = 48 bit）打包进 1 个 uint64_t，天然支持按行位与剪枝（bit1 = 是否有碰撞）。
struct Explosion2BitCache {
  static constexpr int kSide = 24;
  static constexpr std::uint64_t kCollidableBits = 0xAAAAAAAAAAAAAAAAull;

  int x0 = 0, y0 = 0, z0 = 0;
  bool valid = false;
  bool allLoaded = true;
  bool allColumnsLoaded = true;
  bool anyNonAir = false;
  bool anyCollidable = false;
  std::uint32_t nonEmptyYMask = 0;
  std::array<std::uint64_t, kSide * kSide> rows{};

  template <int NX, int NY, int NZ>
  void build(const LocalSectionCache<NX, NY, NZ> &secCache, Vec3 center,
             int worldMinY, int worldMaxY) {
    x0 = floorToInt(center.x) - (kSide / 2);
    y0 = floorToInt(center.y) - (kSide / 2);
    z0 = floorToInt(center.z) - (kSide / 2);
    valid = true;
    allColumnsLoaded = true;
    const int x1 = x0 + kSide - 1;
    const int y1 = y0 + kSide - 1;
    const int z1 = z0 + kSide - 1;
    if (y0 < worldMinY || y1 >= worldMaxY)
      allLoaded = false;
    const int cy0 = std::max(y0, worldMinY);
    const int cy1 = std::min(y1, worldMaxY - 1);
    if (cy0 > cy1)
      return;

    const int sx0 = x0 >> 4, sx1 = x1 >> 4;
    const int sy0 = (cy0 - worldMinY) >> 4, sy1 = (cy1 - worldMinY) >> 4;
    const int sz0 = z0 >> 4, sz1 = z1 >> 4;
    for (int sx = sx0; sx <= sx1; ++sx) {
      const int bx = sx << 4;
      const int lx0 = std::max(0, x0 - bx);
      const int lx1 = std::min(15, x1 - bx);
      for (int sz = sz0; sz <= sz1; ++sz) {
        const int bz = sz << 4;
        const int lz0 = std::max(0, z0 - bz);
        const int lz1 = std::min(15, z1 - bz);
        for (int sy = sy0; sy <= sy1; ++sy) {
          const int by = worldMinY + (sy << 4);
          const BlockSection *sec = secCache.sectionAt(bx, by, bz);
          if (!sec) {
            allLoaded = false;
            allColumnsLoaded = false;
            continue;
          }
          if (sec->hasOnlyAir())
            continue;
          const int ly0 = std::max(0, cy0 - by);
          const int ly1 = std::min(15, cy1 - by);
          const SectionStorage *st = sec->storagePtr();
          if (!st) {
            const std::uint8_t k = classifyBlock2Bit(sec->singleValue());
            if (k == 0)
              continue;
            anyNonAir = true;
            if ((k & 2u) != 0u)
              anyCollidable = true;
            std::uint64_t rowBits = 0;
            for (int lx = lx0; lx <= lx1; ++lx)
              rowBits |= (std::uint64_t{k} << ((bx + lx - x0) * 2));
            for (int ly = ly0; ly <= ly1; ++ly) {
              const int gy = by + ly - y0;
              nonEmptyYMask |= (std::uint32_t{1} << gy);
              const int ry = gy * kSide;
              for (int lz = lz0; lz <= lz1; ++lz)
                rows[static_cast<std::size_t>(ry + (bz + lz - z0))] |= rowBits;
            }
            continue;
          }
          if (st->isDirect()) {
            for (int ly = ly0; ly <= ly1; ++ly) {
              const int yOff = ly << 8;
              for (int lz = lz0; lz <= lz1; ++lz) {
                const int rowOff = yOff | (lz << 4);
                std::uint64_t rowBits = 0;
                for (int lx = lx0; lx <= lx1; ++lx) {
                  const std::uint8_t k = classifyBlock2Bit(
                      st->stateAt(static_cast<std::size_t>(rowOff | lx)));
                  if (k != 0) {
                    anyNonAir = true;
                    if ((k & 2u) != 0u)
                      anyCollidable = true;
                    rowBits |= (std::uint64_t{k} << ((bx + lx - x0) * 2));
                  }
                }
                if (rowBits != 0) {
                  const int gy = by + ly - y0;
                  nonEmptyYMask |= (std::uint32_t{1} << gy);
                  rows[static_cast<std::size_t>(gy * kSide + (bz + lz - z0))] |=
                      rowBits;
                }
              }
            }
            continue;
          }
          std::array<std::uint8_t, 256> smallKind{};
          std::uint8_t *pKind = smallKind.data();
          bool secNonAir = false;
          for (std::uint16_t pi = 0; pi < st->paletteSize; ++pi) {
            const std::uint8_t k = classifyBlock2Bit(st->palettePtr[pi]);
            pKind[pi] = k;
            if (k != 0)
              secNonAir = true;
            if ((k & 2u) != 0u)
              anyCollidable = true;
          }
          if (!secNonAir)
            continue;
          anyNonAir = true;
          for (int ly = ly0; ly <= ly1; ++ly) {
            const int yOff = ly << 8;
            for (int lz = lz0; lz <= lz1; ++lz) {
              const int rowOff = yOff | (lz << 4);
              std::uint64_t rowBits = 0;
              for (int lx = lx0; lx <= lx1; ++lx) {
                const std::uint8_t k =
                    pKind[st->indexAt(static_cast<std::size_t>(rowOff | lx))];
                if (k != 0)
                  rowBits |= (std::uint64_t{k} << ((bx + lx - x0) * 2));
              }
              if (rowBits != 0) {
                const int gy = by + ly - y0;
                nonEmptyYMask |= (std::uint32_t{1} << gy);
                rows[static_cast<std::size_t>(gy * kSide + (bz + lz - z0))] |=
                    rowBits;
              }
            }
          }
        }
      }
    }
  }

  bool contains(int x, int y, int z) const noexcept {
    return static_cast<unsigned>(x - x0) < static_cast<unsigned>(kSide) &&
           static_cast<unsigned>(y - y0) < static_cast<unsigned>(kSide) &&
           static_cast<unsigned>(z - z0) < static_cast<unsigned>(kSide);
  }

  bool isYLayerEmpty(int y) const noexcept {
    return (nonEmptyYMask & (std::uint32_t{1} << (y - y0))) == 0u;
  }

  std::uint8_t get(int x, int y, int z) const noexcept {
    const std::size_t r = static_cast<std::size_t>((y - y0) * kSide + (z - z0));
    return static_cast<std::uint8_t>((rows[r] >> ((x - x0) * 2)) & 3u);
  }

  bool hasNoCollidableInBox(int bx0, int by0, int bz0, int bx1, int by1,
                            int bz1) const noexcept {
    if (bx0 > bx1 || by0 > by1 || bz0 > bz1)
      return true;
    if (!contains(bx0, by0, bz0) || !contains(bx1, by1, bz1))
      return false;
    if (!anyCollidable)
      return true;
    const int width = bx1 - bx0 + 1;
    const std::uint64_t xMask =
        (((std::uint64_t{1} << (width * 2)) - 1u) << ((bx0 - x0) * 2)) &
        kCollidableBits;
    for (int y = by0; y <= by1; ++y) {
      const std::size_t ry = static_cast<std::size_t>((y - y0) * kSide);
      for (int z = bz0; z <= bz1; ++z) {
        if ((rows[ry + static_cast<std::size_t>(z - z0)] & xMask) != 0u)
          return false;
      }
    }
    return true;
  }
};

template <int NX, int NY, int NZ>
bool isBoxAllLoadedAir(const LocalSectionCache<NX, NY, NZ> &cache, int x0,
                       int y0, int z0, int x1, int y1, int z1, int worldMinY,
                       int worldMaxY) noexcept {
  const int cy0 = std::max(y0, worldMinY);
  const int cy1 = std::min(y1, worldMaxY - 1);
  if (cy0 > cy1)
    return true;
  const int sx0 = x0 >> 4;
  const int sx1 = x1 >> 4;
  const int sy0 = (cy0 - worldMinY) >> 4;
  const int sy1 = (cy1 - worldMinY) >> 4;
  const int sz0 = z0 >> 4;
  const int sz1 = z1 >> 4;
  for (int sx = sx0; sx <= sx1; ++sx) {
    const int bx = sx << 4;
    for (int sz = sz0; sz <= sz1; ++sz) {
      const int bz = sz << 4;
      for (int sy = sy0; sy <= sy1; ++sy) {
        const int by = worldMinY + (sy << 4);
        const BlockSection *sec = cache.sectionAt(bx, by, bz);
        if (!sec || !sec->hasOnlyAir())
          return false;
      }
    }
  }
  return true;
}

template <typename PowerT, PowerT StepDecay>
double computeMaxAirDisp(float radius) noexcept {
  PowerT maxP = static_cast<PowerT>(radius) * static_cast<PowerT>(1.300001f);
  int maxStepIdx = 0;
  while (maxP - StepDecay > PowerT{0}) {
    maxP -= StepDecay;
    ++maxStepIdx;
  }
  return static_cast<double>(maxStepIdx) * 0.3 + 1.0e-3;
}

inline int selectBitsetSide(int cx, int cy, int cz, int minX, int minY,
                            int minZ, int maxX, int maxY, int maxZ) noexcept {
  auto fits = [&](int side) noexcept {
    const int half = side / 2;
    return minX >= cx - half && maxX < cx - half + side && minY >= cy - half &&
           maxY < cy - half + side && minZ >= cz - half &&
           maxZ < cz - half + side;
  };
  if (fits(16))
    return 16;
  if (fits(24))
    return 24;
  if (fits(32))
    return 32;
  return 0;
}

// Exhaustively verified across all 2^24 possible 24-bit Java Random::nextFloat()
// outputs for radius=4.0f, PowerT=double, StepDecay=0.22500001.
inline int exactAirStepsR4(std::uint32_t bits) noexcept {
  static constexpr std::array<std::uint32_t, 11> kBounds = {
      873815u,  2446680u,  4019543u,  5592408u,  7165271u,  8738133u,
      10311000u, 11883864u, 13456726u, 15029591u, 16602457u};
  int n = 12;
  for (const std::uint32_t b : kBounds)
    n += static_cast<int>(bits >= b);
  return n;
}

template <int Side, typename PowerT, PowerT StepDecay, bool CheckYBounds>
std::size_t countAllAirExplodedPositions(Vec3 center, float radius,
                                         Random &random, int worldMinY,
                                         int worldMaxY) {
  static_assert(Side == 16 || Side == 24 || Side == 32);
  const auto &steps = explosionSteps();
  const int cx = floorToInt(center.x);
  const int cy = floorToInt(center.y);
  const int cz = floorToInt(center.z);
  std::uint64_t rngState = random.rawState();
  if constexpr (CheckYBounds) {
    if (cy < worldMinY || cy >= worldMaxY) {
      for (std::size_t i = 0; i < steps.size(); ++i)
        (void)Random::nextBitsFromState(rngState, 24);
      random.setRawState(rngState);
      return 0;
    }
  }
  constexpr std::size_t kBits = static_cast<std::size_t>(Side) * Side * Side;
  constexpr std::size_t kWords = (kBits + 63u) / 64u;
  std::array<std::uint64_t, kWords> visited{};

  const int ox = cx - (Side / 2);
  const int oy = cy - (Side / 2);
  const int oz = cz - (Side / 2);

  const auto setBit = [&](int x, int y, int z) noexcept {
    const unsigned ux = static_cast<unsigned>(x - ox);
    const unsigned uy = static_cast<unsigned>(y - oy);
    const unsigned uz = static_cast<unsigned>(z - oz);
    unsigned idx;
    if constexpr (Side == 16) {
      idx = (uy << 8) | (uz << 4) | ux;
    } else if constexpr (Side == 32) {
      idx = (uy << 10) | (uz << 5) | ux;
    } else {
      idx = (uy * static_cast<unsigned>(Side) + uz) *
                static_cast<unsigned>(Side) +
            ux;
    }
    visited[idx >> 6] |= (std::uint64_t{1} << (idx & 63u));
  };

  // Step 0 is identical for all 1,352 rays whenever radius > 0 and cy in bounds.
  setBit(cx, cy, cz);

  const bool fastR4 =
      std::is_same_v<PowerT, double> && (radius == 4.0f) && !CheckYBounds;
  if (fastR4) {
    for (const auto &step : steps) {
      const double stepX = step.x;
      const double stepY = step.y;
      const double stepZ = step.z;
      const std::uint32_t bits = Random::nextBitsFromState(rngState, 24);
      const int nSteps = exactAirStepsR4(bits);
      double xp = center.x + stepX;
      double yp = center.y + stepY;
      double zp = center.z + stepZ;
      for (int s = 0; s < nSteps; ++s) {
        setBit(floorToInt(xp), floorToInt(yp), floorToInt(zp));
        xp += stepX;
        yp += stepY;
        zp += stepZ;
      }
    }
  } else {
    for (const auto &step : steps) {
      const double stepX = step.x;
      const double stepY = step.y;
      const double stepZ = step.z;
      PowerT remainingPower = static_cast<PowerT>(
          radius * (0.7f + Random::nextFloatFromState(rngState) * 0.6f));
      double xp = center.x + stepX;
      double yp = center.y + stepY;
      double zp = center.z + stepZ;
      remainingPower -= StepDecay;
      while (remainingPower > PowerT{0}) {
        const int by = floorToInt(yp);
        if constexpr (CheckYBounds) {
          if (by < worldMinY || by >= worldMaxY)
            break;
        }
        setBit(floorToInt(xp), by, floorToInt(zp));
        xp += stepX;
        yp += stepY;
        zp += stepZ;
        remainingPower -= StepDecay;
      }
    }
  }
  random.setRawState(rngState);

  std::size_t count = 0;
  for (const std::uint64_t word : visited)
    count += static_cast<std::size_t>(std::popcount(word));
  return count;
}

template <typename PowerT, PowerT StepDecay>
std::size_t countAllAirExplodedDispatch(int side, bool checkYBounds, Vec3 center,
                                        float radius, Random &random,
                                        int worldMinY, int worldMaxY) {
  if (!checkYBounds) {
    if (side == 16)
      return countAllAirExplodedPositions<16, PowerT, StepDecay, false>(
          center, radius, random, worldMinY, worldMaxY);
    if (side == 24)
      return countAllAirExplodedPositions<24, PowerT, StepDecay, false>(
          center, radius, random, worldMinY, worldMaxY);
    return countAllAirExplodedPositions<32, PowerT, StepDecay, false>(
        center, radius, random, worldMinY, worldMaxY);
  }
  if (side == 16)
    return countAllAirExplodedPositions<16, PowerT, StepDecay, true>(
        center, radius, random, worldMinY, worldMaxY);
  if (side == 24)
    return countAllAirExplodedPositions<24, PowerT, StepDecay, true>(
        center, radius, random, worldMinY, worldMaxY);
  return countAllAirExplodedPositions<32, PowerT, StepDecay, true>(
      center, radius, random, worldMinY, worldMaxY);
}

// 混合爆炸射线阶段的原位去重栈位图（512 B / 4 KB，零堆分配）：
// 按 Pos::operator< 的 (x, y, z) 字典序排布位索引，未溢出时可直接按 word 顺序扫出
// 已排序的唯一坐标，彻底消除 ~1,800 元素的 std::sort 与射线循环内 push_back。
struct ExplosionPosDeduper {
  static constexpr int kMaxSide = 32;
  static constexpr std::size_t kMaxWords =
      (static_cast<std::size_t>(kMaxSide) * kMaxSide * kMaxSide) / 64u;
  int ox = 0, oy = 0, oz = 0;
  int side = 0; // 0 = disabled, 16 or 32
  bool overflowed = false;
  std::array<std::uint64_t, kMaxWords> bits;

  void init(int cx, int cy, int cz, int requestedSide) noexcept {
    side = requestedSide;
    overflowed = (side == 0);
    if (side == 0)
      return;
    const int half = side / 2;
    ox = cx - half;
    oy = cy - half;
    oz = cz - half;
    const std::size_t words = (side == 16) ? 64u : kMaxWords;
    std::fill_n(bits.data(), words, std::uint64_t{0});
  }

  void emitSorted(std::vector<Pos> &out) const {
    if (side == 16) {
      for (std::size_t w = 0; w < 64u; ++w) {
        std::uint64_t word = bits[w];
        const unsigned base = static_cast<unsigned>(w) << 6;
        while (word != 0u) {
          const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
          const unsigned idx = base | bit;
          const int x = ox + static_cast<int>(idx >> 8);
          const int y = oy + static_cast<int>((idx >> 4) & 15u);
          const int z = oz + static_cast<int>(idx & 15u);
          out.push_back(Pos{x, y, z});
          word &= (word - 1u);
        }
      }
    } else if (side == 32) {
      for (std::size_t w = 0; w < kMaxWords; ++w) {
        std::uint64_t word = bits[w];
        const unsigned base = static_cast<unsigned>(w) << 6;
        while (word != 0u) {
          const unsigned bit = static_cast<unsigned>(std::countr_zero(word));
          const unsigned idx = base | bit;
          const int x = ox + static_cast<int>(idx >> 10);
          const int y = oy + static_cast<int>((idx >> 5) & 31u);
          const int z = oz + static_cast<int>(idx & 31u);
          out.push_back(Pos{x, y, z});
          word &= (word - 1u);
        }
      }
    }
  }

  void insert(int x, int y, int z, std::vector<Pos> &fallbackOut) {
    if (overflowed) {
      fallbackOut.push_back(Pos{x, y, z});
      return;
    }
    const unsigned ux = static_cast<unsigned>(x - ox);
    const unsigned uy = static_cast<unsigned>(y - oy);
    const unsigned uz = static_cast<unsigned>(z - oz);
    const unsigned us = static_cast<unsigned>(side);
    if (ux >= us || uy >= us || uz >= us) {
      emitSorted(fallbackOut);
      overflowed = true;
      fallbackOut.push_back(Pos{x, y, z});
      return;
    }
    const unsigned idx = (side == 16) ? ((ux << 8) | (uy << 4) | uz)
                                      : ((ux << 10) | (uy << 5) | uz);
    bits[idx >> 6] |= (std::uint64_t{1} << (idx & 63u));
  }
};

#if defined(__GNUC__) || defined(__clang__)
[[gnu::noinline]]
#endif
bool hitComplexCell(World &world, Vec3 from, Vec3 to, Pos pos,
                    BlockState::Id stateId, const CollisionContext &context) {
  const BlockState state = BlockState::fromId(stateId);
  VoxelShape dynamicShape;
  const VoxelShape &shape =
      (state.is(Blocks::MOVING_PISTON) || isContextualCollisionBlock(state))
          ? (dynamicShape = collisionShape(world, pos, state, context),
             dynamicShape)
          : collisionShape(state);
  for (const auto &b : shape) {
    if (clipSegmentBox(from, to, b.x0 / 16.0 + pos.x, b.y0 / 16.0 + pos.y,
                       b.z0 / 16.0 + pos.z, b.x1 / 16.0 + pos.x,
                       b.y1 / 16.0 + pos.y, b.z1 / 16.0 + pos.z))
      return true;
  }
  return false;
}

inline bool clipUnitBoxFast(Vec3 from, double invX, double invY, double invZ,
                            bool smallX, bool smallY, bool smallZ, int x, int y,
                            int z) noexcept {
  double tMin = 0.0, tMax = 1.0;
  auto axis = [&](double start, double inv, bool small, double minB,
                  double maxB) noexcept {
    if (small)
      return start >= minB && start <= maxB;
    double t1 = (minB - start) * inv;
    double t2 = (maxB - start) * inv;
    if (t1 > t2)
      std::swap(t1, t2);
    tMin = std::max(tMin, t1);
    tMax = std::min(tMax, t2);
    return tMin <= tMax;
  };
  return axis(from.x, invX, smallX, x, x + 1.0) &&
         axis(from.y, invY, smallY, y, y + 1.0) &&
         axis(from.z, invZ, smallZ, z, z + 1.0);
}

template <int NX, int NY, int NZ>
bool clipWithCache(World &world, Vec3 from, Vec3 to,
                   const LocalSectionCache<NX, NY, NZ> &cache,
                   const Explosion2BitCache *grid2b,
                   const CollisionContext &context) {
  const double rawX = to.x - from.x;
  const double rawY = to.y - from.y;
  const double rawZ = to.z - from.z;
  const bool smallX = std::abs(rawX) < 1.0e-7;
  const bool smallY = std::abs(rawY) < 1.0e-7;
  const bool smallZ = std::abs(rawZ) < 1.0e-7;
  const double invX = smallX ? 0.0 : 1.0 / rawX;
  const double invY = smallY ? 0.0 : 1.0 / rawY;
  const double invZ = smallZ ? 0.0 : 1.0 / rawZ;
  const double fromX = from.x - rawX * 1.0e-7;
  const double fromY = from.y - rawY * 1.0e-7;
  const double fromZ = from.z - rawZ * 1.0e-7;
  const double toX = to.x + rawX * 1.0e-7;
  const double toY = to.y + rawY * 1.0e-7;
  const double toZ = to.z + rawZ * 1.0e-7;

  const auto hits = [&](int x, int y, int z) -> bool {
    if (grid2b && grid2b->contains(x, y, z)) {
      const std::uint8_t code = grid2b->get(x, y, z);
      if ((code & 2u) == 0u) // 0=空气, 1=无碰撞非空
        return false;
      if (code == 3u) // 3=非上下文完整方块
        return clipUnitBoxFast(from, invX, invY, invZ, smallX, smallY, smallZ,
                               x, y, z);
      // 2=不完整/动态/上下文相关方块（如细雪、脚手架、移动活塞）
      const BlockState::Id stateId = cache.getStateId(x, y, z);
      return stateId != 0 &&
             hitComplexCell(world, from, to, {x, y, z}, stateId, context);
    }
    const BlockSection *sec = cache.sectionAt(x, y, z);
    if (!sec || sec->hasOnlyAir())
      return false;
    const BlockState::Id stateId =
        sec->get(((y & 15) << 8) | ((z & 15) << 4) | (x & 15));
    if (stateId == 0)
      return false;
    const BlockState state = BlockState::fromId(stateId);
    if (isContextualCollisionBlock(state))
      return hitComplexCell(world, from, to, {x, y, z}, stateId, context);
    const BlockCollisionKind kind = stateCollisionKindId(stateId);
    if (kind == BlockCollisionKind::Empty)
      return false;
    if (kind == BlockCollisionKind::FullCube)
      return clipUnitBoxFast(from, invX, invY, invZ, smallX, smallY, smallZ, x,
                             y, z);
    return hitComplexCell(world, from, to, {x, y, z}, stateId, context);
  };

  int cellX = floorToInt(fromX);
  int cellY = floorToInt(fromY);
  int cellZ = floorToInt(fromZ);
  if (hits(cellX, cellY, cellZ))
    return true;

  const double dx = toX - fromX;
  const double dy = toY - fromY;
  const double dz = toZ - fromZ;
  const int stepX = dx == 0.0 ? 0 : (dx > 0.0 ? 1 : -1);
  const int stepY = dy == 0.0 ? 0 : (dy > 0.0 ? 1 : -1);
  const int stepZ = dz == 0.0 ? 0 : (dz > 0.0 ? 1 : -1);
  const double deltaX =
      stepX == 0 ? std::numeric_limits<double>::max() : stepX / dx;
  const double deltaY =
      stepY == 0 ? std::numeric_limits<double>::max() : stepY / dy;
  const double deltaZ =
      stepZ == 0 ? std::numeric_limits<double>::max() : stepZ / dz;
  const double fracX = fromX - std::floor(fromX);
  const double fracY = fromY - std::floor(fromY);
  const double fracZ = fromZ - std::floor(fromZ);
  double nextX = deltaX * (stepX > 0 ? 1.0 - fracX : fracX);
  double nextY = deltaY * (stepY > 0 ? 1.0 - fracY : fracY);
  double nextZ = deltaZ * (stepZ > 0 ? 1.0 - fracZ : fracZ);

  while (nextX <= 1.0 || nextY <= 1.0 || nextZ <= 1.0) {
    if (nextX < nextY) {
      if (nextX < nextZ) {
        cellX += stepX;
        nextX += deltaX;
      } else {
        cellZ += stepZ;
        nextZ += deltaZ;
      }
    } else if (nextY < nextZ) {
      cellY += stepY;
      nextY += deltaY;
    } else {
      cellZ += stepZ;
      nextZ += deltaZ;
    }
    if (hits(cellX, cellY, cellZ))
      return true;
  }
  return false;
}
template <int NX, int NY, int NZ>
double seenPercent(World &world, Vec3 center, Entity &entity,
                   const LocalSectionCache<NX, NY, NZ> &cache,
                   const Explosion2BitCache *grid2b) {
  Aabb bb = entity.boundingBox();
  double xs = 1.0 / ((bb.maxX - bb.minX) * 2.0 + 1.0);
  double ys = 1.0 / ((bb.maxY - bb.minY) * 2.0 + 1.0);
  double zs = 1.0 / ((bb.maxZ - bb.minZ) * 2.0 + 1.0);
  double xOffset = (1.0 - std::floor(1.0 / xs) * xs) / 2.0;
  double zOffset = (1.0 - std::floor(1.0 / zs) * zs) / 2.0;
  if (xs < 0 || ys < 0 || zs < 0)
    return 0;
  const int bx0 = floorToInt(std::min(center.x, bb.minX + xOffset) - 1.0e-4);
  const int by0 = floorToInt(std::min(center.y, bb.minY) - 1.0e-4);
  const int bz0 = floorToInt(std::min(center.z, bb.minZ + zOffset) - 1.0e-4);
  const int bx1 = floorToInt(std::max(center.x, bb.maxX + xOffset) + 1.0e-4);
  const int by1 = floorToInt(std::max(center.y, bb.maxY) + 1.0e-4);
  const int bz1 = floorToInt(std::max(center.z, bb.maxZ + zOffset) + 1.0e-4);
  if (grid2b ? grid2b->hasNoCollidableInBox(bx0, by0, bz0, bx1, by1, bz1)
             : cache.isAllAirInBox(bx0, by0, bz0, bx1, by1, bz1)) {
    return 1.0;
  }
  // Matches ServerExplosion.getSeenPercent (ServerExplosion.java:90-106):
  // evaluate block collision shapes with CollisionContext.of(entity) so
  // contextual blocks (e.g. PowderSnow for leather-boots vs barefoot) match
  // Vanilla exposure while ordinary blocks retain cached static shapes.
  const CollisionContext context = CollisionContext::of(&entity);
  int hits = 0, count = 0;
  for (double xx = 0; xx <= 1.0; xx += xs)
    for (double yy = 0; yy <= 1.0; yy += ys)
      for (double zz = 0; zz <= 1.0; zz += zs) {
        Vec3 from{bb.minX + xx * (bb.maxX - bb.minX) + xOffset,
                  bb.minY + yy * (bb.maxY - bb.minY),
                  bb.minZ + zz * (bb.maxZ - bb.minZ) + zOffset};
        if (!clipWithCache(world, from, center, cache, grid2b, context))
          ++hits;
        ++count;
      }
  return count ? static_cast<double>(hits) / count : 0;
}
struct ExplosionStack {
  Pos pos;
  ItemStack stack;
};
void addExplosionStack(std::vector<ExplosionStack> &stacks,
                       const ItemStack &input, Pos pos) {
  ItemStack remaining = input;
  for (auto &entry : stacks) {
    if (!entry.stack.isSameItemSameComponents(remaining))
      continue;
    if (entry.stack.count + remaining.count > remaining.maxStackSize())
      continue;
    const int maxCount = std::min(entry.stack.maxStackSize(), 16);
    if (entry.stack.count >= maxCount)
      continue;
    const int delta = std::min(maxCount - entry.stack.count, remaining.count);
    entry.stack.count += delta;
    remaining.count -= delta;
    if (remaining.count <= 0)
      return;
  }
  if (remaining.count > 0)
    stacks.push_back({pos, remaining});
}

ExplosionInteraction inferExplosionInteraction(const Entity *source) {
  if (!source)
    return ExplosionInteraction::Block;
  if (dynamic_cast<const PrimedTnt *>(source) != nullptr ||
      dynamic_cast<const MinecartTNT *>(source) != nullptr) {
    return ExplosionInteraction::Tnt;
  }
  if (dynamic_cast<const Mob *>(source) != nullptr ||
      dynamic_cast<const LargeFireball *>(source) != nullptr ||
      dynamic_cast<const WitherSkull *>(source) != nullptr) {
    return ExplosionInteraction::Mob;
  }
  return ExplosionInteraction::Block;
}
struct ExplosionBlockDrops {
  LivingEntity *indirectSource;
  std::vector<ExplosionStack> stacks;
};

void collectExplosionBlockDrop(void *data, Pos pos, const ItemStack &stack) {
  addExplosionStack(static_cast<ExplosionBlockDrops *>(data)->stacks, stack, pos);
}

} // namespace

LivingEntity *explosionBlockIndirectSource(World &world,
                                           const ExplosionHitContext &ctx) {
  if (ctx.onDrop == &collectExplosionBlockDrop)
    return static_cast<ExplosionBlockDrops *>(ctx.dropUserData)->indirectSource;
  return indirectExplosionSource(world, ctx.sourceEntity);
}

ExplosionResult World::explode(
    Entity *source, Vec3 center, float radius, bool fire,
    const DamageSource *damageSource,
    std::optional<ExplosionInteraction> interaction,
    const ExplosionDamageCalculator *damageCalculator) {
  gameEvent(GameEventId::Explode, center, GameEventContext::of(source));
  const ExplosionInteraction effectiveInteraction =
      interaction.value_or(inferExplosionInteraction(source));
  enum class DestroyMode { Keep, Destroy, DestroyWithDecay };
  DestroyMode destroyMode = DestroyMode::DestroyWithDecay;
  switch (effectiveInteraction) {
  case ExplosionInteraction::None:
    destroyMode = DestroyMode::Keep;
    break;
  case ExplosionInteraction::Block:
    destroyMode = rules.blockExplosionDropDecay ? DestroyMode::DestroyWithDecay
                                                : DestroyMode::Destroy;
    break;
  case ExplosionInteraction::Mob:
    if (!rules.mobGriefing)
      destroyMode = DestroyMode::Keep;
    else
      destroyMode = rules.mobExplosionDropDecay ? DestroyMode::DestroyWithDecay
                                                : DestroyMode::Destroy;
    break;
  case ExplosionInteraction::Tnt:
    destroyMode = rules.tntExplosionDropDecay ? DestroyMode::DestroyWithDecay
                                              : DestroyMode::Destroy;
    break;
  case ExplosionInteraction::Trigger:
    destroyMode = DestroyMode::Keep;
    break;
  }

  ExplosionResult result;
  // ServerExplosion.calculateExplodedPositions.
  // TODO: generic block-entity explosion hooks.
  LivingEntity *const indirectSource = indirectExplosionSource(*this, source);
  const DamageSource effectiveDamageSource =
      damageSource ? *damageSource
                   : DamageSource::fromKind(DamageKind::Explosion,
                                            indirectSource,
                                            source, center);
  if (!explosionWorkspace_)
    explosionWorkspace_.reset(new ExplosionWorkspace());
  struct FrameLease {
    ExplosionWorkspace &workspace;
    ExplosionWorkspace::Frame &frame;
    explicit FrameLease(ExplosionWorkspace &ws)
        : workspace(ws), frame(ws.acquireFrame()) {}
    ~FrameLease() { workspace.releaseFrame(); }
  } workspaceLease(*explosionWorkspace_);
  std::vector<Pos> &toBlow = workspaceLease.frame.targets;
  toBlow.clear();
  auto &stats = diagnostics().explosionStats;
  ++stats.explosions;
  // Lithium-style direct-mapped cache: the ray shell samples the same block
  // positions many times, so the state/fluid/resistance lookup is memoised
  // instead of hitting the chunk map on every step. The table outlives a single
  // explosion, so a generation stamp replaces the per-call zero fill.
  if (++workspaceLease.frame.generation == 0) {
    for (auto &entry : workspaceLease.frame.cache)
      entry.generation = 0;
    for (auto &entry : workspaceLease.frame.flatCache)
      entry.generation = 0;
    workspaceLease.frame.generation = 1;
  }
  const std::uint32_t generation = workspaceLease.frame.generation;
  auto &blockCache = workspaceLease.frame.cache;
  auto &flatCache = workspaceLease.frame.flatCache;
  constexpr std::uint64_t kBlockCacheShift = 55; // 64 - 9
  const auto blockKey = [](Pos p) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) &
            0x3FFFFFFull)
               << 38 |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.z)) &
            0x3FFFFFFull)
               << 12 |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.y)) &
            0xFFFull);
  };
  Explosion2BitCache grid2b;
  const double blockReach =
      radius > 0.0f
          ? (std::floor((static_cast<double>(radius) * 1.300001) / 0.22500001) +
             2.0) *
                0.3
          : 0.0;
  // 2-bit 网格以 center ± kSide/2 独立展开，区段窗口必须同时覆盖网格与射线/实体
  // 可达范围；否则网格边缘几列会静默回退到 loadedSectionAt 的哈希查找，破坏窗口
  // “零哈希”的前提。窗口仍用 fromBox 以最小角取整，保证网格起点总在窗口内。
  const double gridHalf =
      static_cast<double>(Explosion2BitCache::kSide) / 2.0;
  const double cacheReach = std::max(
      {blockReach, static_cast<double>(radius) * 2.0 + 2.0, gridHalf});
  const Aabb cacheWindow{center.x - cacheReach, center.y - cacheReach,
                         center.z - cacheReach, center.x + cacheReach,
                         center.y + cacheReach, center.z + cacheReach};
  const LocalSectionCache<4, 4, 4> sectionCache =
      LocalSectionCache<4, 4, 4>::fromBox(*this, cacheWindow);

  const bool sourceHasDefaultBlockExplode =
      (source == nullptr) || (typeid(*source) == typeid(PrimedTnt));
  const int centerBlockX = floorToInt(center.x);
  const int centerBlockY = floorToInt(center.y);
  const int centerBlockZ = floorToInt(center.z);
  bool allAirFastPathHandled = false;
  std::size_t allAirUniqueCount = 0;
  bool deduperUsedWithoutOverflow = false;

  {
    int allAirBitsetSide = 0;
    bool allAirInReach = false;
    bool allAirNeedsYBounds = false;
    if (radius > 0.0f && !disableExplosionGrid && !fire &&
        damageCalculator == nullptr && sourceHasDefaultBlockExplode) {
      const double maxAirDisp = computeMaxAirDisp<double, 0.22500001>(radius);
      const int reachMinX = floorToInt(center.x - maxAirDisp);
      const int reachMaxX = floorToInt(center.x + maxAirDisp);
      const int reachMinY = floorToInt(center.y - maxAirDisp);
      const int reachMaxY = floorToInt(center.y + maxAirDisp);
      const int reachMinZ = floorToInt(center.z - maxAirDisp);
      const int reachMaxZ = floorToInt(center.z + maxAirDisp);
      allAirNeedsYBounds = (reachMinY < minY_ || reachMaxY >= maxY_);
      allAirBitsetSide =
          selectBitsetSide(centerBlockX, centerBlockY, centerBlockZ, reachMinX,
                           reachMinY, reachMinZ, reachMaxX, reachMaxY, reachMaxZ);
      if (allAirBitsetSide != 0) {
        allAirInReach = isBoxAllLoadedAir(sectionCache, reachMinX, reachMinY,
                                          reachMinZ, reachMaxX, reachMaxY,
                                          reachMaxZ, minY_, maxY_);
      }
    }
    if (!allAirInReach && radius > 0.0f && radius <= 4.0f &&
        !disableExplosionGrid && damageCalculator == nullptr &&
        !sectionCache.isAllAir()) {
      grid2b.build(sectionCache, center, minY_, maxY_);
      if (allAirBitsetSide != 0 && grid2b.allColumnsLoaded &&
          !grid2b.anyNonAir) {
        const double maxAirDisp = computeMaxAirDisp<double, 0.22500001>(radius);
        const int reachMinX = floorToInt(center.x - maxAirDisp);
        const int reachMaxX = floorToInt(center.x + maxAirDisp);
        const int reachMinY = floorToInt(center.y - maxAirDisp);
        const int reachMaxY = floorToInt(center.y + maxAirDisp);
        const int reachMinZ = floorToInt(center.z - maxAirDisp);
        const int reachMaxZ = floorToInt(center.z + maxAirDisp);
        if (grid2b.contains(reachMinX, reachMinY, reachMinZ) &&
            grid2b.contains(reachMaxX, reachMaxY, reachMaxZ)) {
          allAirNeedsYBounds = (reachMinY < minY_ || reachMaxY >= maxY_);
          allAirInReach = true;
        }
      }
    }
    const Explosion2BitCache *grid2bPtr = grid2b.valid ? &grid2b : nullptr;
    const auto &steps = explosionSteps();
    if (radius <= 0.0f) {
      for (std::size_t i = 0; i < steps.size(); ++i)
        (void)random.nextFloat();
    } else if (allAirInReach) {
      allAirFastPathHandled = true;
      if (destroyMode == DestroyMode::Keep) {
        for (std::size_t i = 0; i < steps.size(); ++i)
          (void)random.nextFloat();
      } else {
        allAirUniqueCount = countAllAirExplodedDispatch<double, 0.22500001>(
            allAirBitsetSide, allAirNeedsYBounds, center, radius, random, minY_,
            maxY_);
      }
    } else {
      ExplosionPosDeduper deduper;
      const int deduperSide =
          (!disableExplosionGrid && radius <= 4.0f)
              ? 16
              : ((!disableExplosionGrid && radius <= 8.0f) ? 32 : 0);
      deduper.init(centerBlockX, centerBlockY, centerBlockZ, deduperSide);
      const bool hasCustomShouldExplode =
          !sourceHasDefaultBlockExplode ||
          (damageCalculator != nullptr &&
           damageCalculator->shouldBlockExplode != nullptr);
      const bool checkYBounds = (centerBlockY - static_cast<int>(std::ceil(blockReach)) < minY_) ||
                                (centerBlockY + static_cast<int>(std::ceil(blockReach)) >= maxY_);
      const bool useFlatCache = (radius <= 4.0f);
      const int flatOx = centerBlockX - 8;
      const int flatOy = centerBlockY - 8;
      const int flatOz = centerBlockZ - 8;
      auto probeBlock = [&](int blockX, int blockY, int blockZ,
                            float &outRes, std::uint32_t &outStateId,
                            bool &outHasRes) -> bool {
        ++stats.probes;
        const Pos pos{blockX, blockY, blockZ};
        const BlockSection *sec =
            sectionCache.sectionAt(blockX, blockY, blockZ);
        const bool loaded = (sec != nullptr);
        const BlockState state =
            (loaded && !sec->hasOnlyAir())
                ? BlockState::fromId(sec->get(((blockY & 15) << 8) |
                                              ((blockZ & 15) << 4) |
                                              (blockX & 15)))
                : airState();
        const bool fluid = isLiquidBlock(state) || waterloggedOf(state);
        std::optional<float> defaultRes;
        if (!state.isAir() || fluid) {
          float blast = static_cast<float>(std::max(
              static_cast<double>(blockMetadata(state).explosionResistance),
              fluid ? 100.0 : 0.0));
          if (source != nullptr) {
            const FluidState fs =
                fluid ? resolveEntityFluidState(state) : FluidState{};
            blast = source->getBlockExplosionResistance(*this, pos, state, fs,
                                                        blast);
          }
          defaultRes = blast;
        }
        std::optional<float> effectiveRes = defaultRes;
        if (damageCalculator != nullptr &&
            damageCalculator->getBlockExplosionResistance != nullptr) {
          const FluidState fs =
              fluid ? resolveEntityFluidState(state) : FluidState{};
          effectiveRes = damageCalculator->getBlockExplosionResistance(
              damageCalculator->userData, *this, pos, state, fs, defaultRes);
        }
        outHasRes = effectiveRes.has_value();
        outStateId = state.id();
        // Cache the per-step loss, (resistance + 0.3) * 0.3.
        outRes = effectiveRes ? (*effectiveRes + 0.3f) * 0.3f : 0.0f;
        return loaded;
      };
      std::uint64_t rngState = random.rawState();
      auto runMixedRays = [&](auto checkYTag) {
        constexpr bool kCheckY = decltype(checkYTag)::value;
        for (const auto &step : steps) {
          const double stepX = step.x;
          const double stepY = step.y;
          const double stepZ = step.z;
          double remainingPower =
              radius * (0.7f + Random::nextFloatFromState(rngState) * 0.6f);
          double xp = center.x, yp = center.y, zp = center.z;
          // A 0.3 step usually stays inside the same block. Reuse the previous
          // block's resistance instead of probing the cache again
          // (lithium's prevX/prevY/prevZ shortcut).
          int prevX = std::numeric_limits<int>::min();
          int prevY = std::numeric_limits<int>::min();
          int prevZ = std::numeric_limits<int>::min();
          float prevResistance = 0.0f;
          std::uint32_t prevStateId = airState().id();
          bool prevHasResistance = false;
          while (remainingPower > 0) {
            const int blockX = floorToInt(xp);
            const int blockY = floorToInt(yp);
            const int blockZ = floorToInt(zp);
            const bool sameBlock =
                blockX == prevX && blockY == prevY && blockZ == prevZ;
            if (!sameBlock) {
              if constexpr (kCheckY) {
                if (blockY < minY_ || blockY >= maxY_)
                  break;
              }
              if (grid2bPtr && grid2bPtr->allColumnsLoaded &&
                  grid2bPtr->contains(blockX, blockY, blockZ) &&
                  (grid2bPtr->isYLayerEmpty(blockY) ||
                   grid2bPtr->get(blockX, blockY, blockZ) == 0u)) {
                prevX = blockX;
                prevY = blockY;
                prevZ = blockZ;
                prevResistance = 0.0f;
                prevStateId = airState().id();
                prevHasResistance = false;
              } else {
                bool cellLoaded = false;
                const unsigned fx = static_cast<unsigned>(blockX - flatOx);
                const unsigned fy = static_cast<unsigned>(blockY - flatOy);
                const unsigned fz = static_cast<unsigned>(blockZ - flatOz);
                if (useFlatCache && ((fx | fy | fz) < 16u)) {
                  ExplosionWorkspace::FlatEntry &entry =
                      flatCache[(fy << 8) | (fz << 4) | fx];
                  if (entry.generation != generation) {
                    float res = 0.0f;
                    std::uint32_t stId = 0;
                    bool hasRes = false;
                    const bool loaded =
                        probeBlock(blockX, blockY, blockZ, res, stId, hasRes);
                    entry.generation = generation;
                    entry.stateId = stId;
                    entry.resistance = res;
                    entry.flags =
                        static_cast<std::uint8_t>((loaded ? 1u : 0u) |
                                                  (hasRes ? 2u : 0u));
                  }
                  cellLoaded = (entry.flags & 1u) != 0u;
                  if (cellLoaded) {
                    prevResistance = entry.resistance;
                    prevStateId = entry.stateId;
                    prevHasResistance = (entry.flags & 2u) != 0u;
                  }
                } else {
                  const Pos pos{blockX, blockY, blockZ};
                  const std::uint64_t key = blockKey(pos);
                  ExplosionWorkspace::CacheEntry &cached =
                      blockCache[(key * 0x9E3779B97F4A7C15ull) >>
                                 kBlockCacheShift];
                  if (cached.generation != generation || cached.key != key) {
                    float res = 0.0f;
                    std::uint32_t stId = 0;
                    bool hasRes = false;
                    const bool loaded =
                        probeBlock(blockX, blockY, blockZ, res, stId, hasRes);
                    cached.key = key;
                    cached.generation = generation;
                    cached.hasResistance = hasRes;
                    cached.stateId = stId;
                    cached.resistance = res;
                    cached.loaded = loaded;
                  }
                  cellLoaded = cached.loaded;
                  if (cellLoaded) {
                    prevResistance = cached.resistance;
                    prevStateId = cached.stateId;
                    prevHasResistance = cached.hasResistance;
                  }
                }
                if (!cellLoaded)
                  break;
                prevX = blockX;
                prevY = blockY;
                prevZ = blockZ;
              }
            }
            if (prevHasResistance)
              remainingPower -= prevResistance;
            // ServerExplosion includes air in the candidate set and shuffle.
            if (!sameBlock && remainingPower > 0) {
              if (!hasCustomShouldExplode) {
                deduper.insert(blockX, blockY, blockZ, toBlow);
              } else {
                const Pos pos{blockX, blockY, blockZ};
                const BlockState prevState = BlockState::fromId(prevStateId);
                if ((!damageCalculator || !damageCalculator->shouldBlockExplode ||
                     damageCalculator->shouldBlockExplode(
                         damageCalculator->userData, *this, pos, prevState,
                         remainingPower)) &&
                    (!source ||
                     source->shouldBlockExplode(
                         *this, pos, prevState,
                         static_cast<float>(remainingPower)))) {
                  deduper.insert(blockX, blockY, blockZ, toBlow);
                }
              }
            }
            xp += stepX;
            yp += stepY;
            zp += stepZ;
            // ServerExplosionMine: constant fall-off per step.
            remainingPower -= 0.22500001;
          }
        }
      };
      if (checkYBounds)
        runMixedRays(std::true_type{});
      else
        runMixedRays(std::false_type{});
      random.setRawState(rngState);
      deduperUsedWithoutOverflow = (deduperSide != 0 && !deduper.overflowed);
      if (deduperUsedWithoutOverflow) {
        deduper.emitSorted(toBlow);
      }
      stats.candidates += toBlow.size();
    }
    // ServerExplosion.hurtEntities.
    if (radius >= 1.0e-5f) {
      const double doubleRadius = radius * 2.0;
      const double maxDistSqrGuard = doubleRadius * doubleRadius * (1.0 + 1.0e-12);
      Aabb area{std::floor(center.x - doubleRadius - 1.0),
                std::floor(center.y - doubleRadius - 1.0),
                std::floor(center.z - doubleRadius - 1.0),
                std::floor(center.x + doubleRadius + 1.0) + 1.0,
                std::floor(center.y + doubleRadius + 1.0) + 1.0,
                std::floor(center.z + doubleRadius + 1.0) + 1.0};
      auto candidates = entitiesIn(area);
      for (Entity *entity : candidates) {
        if (!entity || entity == source || entity->isRemoved())
          continue;
        const double distSqr = entity->distanceToSqr(center);
        if (distSqr > maxDistSqrGuard)
          continue;
        const double dist = std::sqrt(distSqr) / doubleRadius;
        if (dist > 1.0 ||
            entity->ignoreExplosion(*this, effectiveInteraction,
                                    indirectSource)) {
          continue;
        }
        Vec3 origin = dynamic_cast<PrimedTnt *>(entity)
                          ? entity->position
                          : entity->eyePosition();
        Vec3 direction = (origin - center).normalize();
        double exposure =
            seenPercent(*this, center, *entity, sectionCache, grid2bPtr);
        double power = (1.0 - dist) * exposure;
        float damage =
            static_cast<float>((power * power + power) / 2.0 * 7.0 * doubleRadius +
                               1.0);
        entity->hurtServer(*this, effectiveDamageSource, damage);
        if (entity->isRemoved())
          continue;
        double knockbackPower = (1.0 - dist) * exposure;
        if (const auto *living = dynamic_cast<const LivingEntity *>(entity)) {
          const double res = std::clamp(
              living->attributeValue(AttributeId::ExplosionKnockbackResistance),
              0.0, 1.0);
          knockbackPower *= (1.0 - res);
        }
        const Vec3 knockback = direction * knockbackPower;
        entity->push(knockback);
        if (hasTag(entity->typeName(), EntityTypeTag::RedirectableProjectile)) {
          if (auto *proj = dynamic_cast<Projectile *>(entity)) {
            if (effectiveDamageSource.causingEntity != nullptr)
              proj->setOwner(effectiveDamageSource.causingEntity);
          }
        } else if (const auto *sp =
                       dynamic_cast<const ServerPlayer *>(entity)) {
          if (!sp->isSpectator() && (!sp->creative || !sp->flying))
            result.hitPlayers.push_back({sp->id, knockback});
        }
        entity->onExplosionHit(*this, source);
      }
    }
  }
  // ServerExplosion.interactWithBlocks.
  // Deduplicate first, then shuffle with world.random matching Util.shuffle(toBlow, random).
  if (allAirFastPathHandled) {
    if (destroyMode != DestroyMode::Keep) {
      for (std::size_t i = allAirUniqueCount; i > 1; --i)
        (void)random.nextInt(static_cast<int>(i));
    }
  } else {
    if (!deduperUsedWithoutOverflow) {
      std::sort(toBlow.begin(), toBlow.end());
      toBlow.erase(std::unique(toBlow.begin(), toBlow.end()), toBlow.end());
    }
    if (destroyMode != DestroyMode::Keep) {
      for (std::size_t i = toBlow.size(); i > 1; --i) {
        const int swapTo = random.nextInt(static_cast<int>(i));
        std::swap(toBlow[i - 1], toBlow[static_cast<std::size_t>(swapTo)]);
      }
      ExplosionBlockDrops drops{indirectSource, {}};
      ExplosionHitContext destroyCtx;
      destroyCtx.interaction = ExplosionBlockInteraction::Destroy;
      if (destroyMode == DestroyMode::DestroyWithDecay)
        destroyCtx.explosionRadius = radius;
      destroyCtx.sourceEntity = source;
      destroyCtx.dropUserData = &drops;
      destroyCtx.onDrop = &collectExplosionBlockDrop;
      for (const auto pos : toBlow) {
        if (grid2b.valid && grid2b.contains(pos.x, pos.y, pos.z) &&
            grid2b.get(pos.x, pos.y, pos.z) == 0u)
          continue;
        const BlockState::Id stateId =
            sectionCache.getStateId(pos.x, pos.y, pos.z);
        if (stateId == 0)
          continue;
        const auto state = BlockState::fromId(stateId);
        if (state.isAir())
          continue;
        ++stats.destroyed;
        ++result.blockCount;
        state.block().onExplosionHit(*this, pos, state, destroyCtx);
      }
      for (const auto &entry : drops.stacks)
        popLootBlockResource(*this, entry.pos, entry.stack, rules.blockDrops);
    }
    if (fire) {
      for (const Pos pos : toBlow) {
        if (random.nextInt(3) == 0 &&
            BlockState::fromId(sectionCache.getStateId(pos.x, pos.y, pos.z))
                .isAir() &&
            isSolidRenderState(BlockState::fromId(
                sectionCache.getStateId(pos.x, pos.y - 1, pos.z)))) {
          setBlock(pos, firePlacementState(*this, pos), 3);
        }
      }
    }
  }
  lastExplosionResult_ = result;
  if (observers().explosionObserver)
    observers().explosionObserver(center, radius, result.blockCount);
  return result;
}

ExplosionResult World::explodeTriggerBlock(Entity *source, Vec3 center,
                                           float radius,
                                           float knockbackMultiplier) {
  // Matches ServerExplosion.explode (ServerExplosion.java:122-250) with
  // WindCharge / AbstractWindCharge SimpleExplosionDamageCalculator
  // (WindCharge.java:23-25, SimpleExplosionDamageCalculator.java:27-52):
  //   1. Cast resistance-aware blast rays respecting
  //      BlockTag::BlocksWindChargeExplosions (resistance = 3600000.0F).
  //   2. Compute entity exposure and apply knockback BEFORE block triggers so
  //      mutated doors/trapdoors/gates cannot alter the same burst's exposure.
  //   3. Deduplicate, shuffle, and invoke block onExplosionHit(TriggerBlock).
  gameEvent(GameEventId::Explode, center, GameEventContext::of(source));
  ExplosionResult result;
  if (!explosionWorkspace_)
    explosionWorkspace_.reset(new ExplosionWorkspace());
  struct FrameLease {
    ExplosionWorkspace &workspace;
    ExplosionWorkspace::Frame &frame;
    explicit FrameLease(ExplosionWorkspace &ws)
        : workspace(ws), frame(ws.acquireFrame()) {}
    ~FrameLease() { workspace.releaseFrame(); }
  } workspaceLease(*explosionWorkspace_);
  std::vector<Pos> &toBlow = workspaceLease.frame.targets;
  toBlow.clear();

  const bool canTrigger =
      !(source != nullptr &&
        source->typeName() == "minecraft:breeze_wind_charge" &&
        !rules.mobGriefing);

  const double blockReach =
      radius > 0.0f
          ? (std::floor((static_cast<double>(radius) * 1.300001) / 0.22500001) +
             2.0) *
                0.3
          : 0.0;
  const double gridHalf =
      static_cast<double>(Explosion2BitCache::kSide) / 2.0;
  const double cacheReach = std::max(
      {blockReach, static_cast<double>(radius) * 2.0 + 2.0, gridHalf});
  const Aabb cacheWindow{center.x - cacheReach, center.y - cacheReach,
                         center.z - cacheReach, center.x + cacheReach,
                         center.y + cacheReach, center.z + cacheReach};
  const LocalSectionCache<4, 4, 4> sectionCache =
      LocalSectionCache<4, 4, 4>::fromBox(*this, cacheWindow);
  Explosion2BitCache grid2b;

  const int centerBlockX = floorToInt(center.x);
  const int centerBlockY = floorToInt(center.y);
  const int centerBlockZ = floorToInt(center.z);
  bool allAirFastPathHandled = false;
  std::size_t allAirUniqueCount = 0;
  bool deduperUsedWithoutOverflow = false;

  {
    int allAirBitsetSide = 0;
    bool allAirInReach = false;
    bool allAirNeedsYBounds = false;
    if (radius > 0.0f && !disableExplosionGrid) {
      const double maxAirDisp = computeMaxAirDisp<float, 0.22500001f>(radius);
      const int reachMinX = floorToInt(center.x - maxAirDisp);
      const int reachMaxX = floorToInt(center.x + maxAirDisp);
      const int reachMinY = floorToInt(center.y - maxAirDisp);
      const int reachMaxY = floorToInt(center.y + maxAirDisp);
      const int reachMinZ = floorToInt(center.z - maxAirDisp);
      const int reachMaxZ = floorToInt(center.z + maxAirDisp);
      allAirNeedsYBounds = (reachMinY < minY_ || reachMaxY >= maxY_);
      allAirBitsetSide =
          selectBitsetSide(centerBlockX, centerBlockY, centerBlockZ, reachMinX,
                           reachMinY, reachMinZ, reachMaxX, reachMaxY, reachMaxZ);
      if (allAirBitsetSide != 0) {
        allAirInReach = isBoxAllLoadedAir(sectionCache, reachMinX, reachMinY,
                                          reachMinZ, reachMaxX, reachMaxY,
                                          reachMaxZ, minY_, maxY_);
      }
    }
    if (!allAirInReach && radius > 0.0f && radius <= 4.0f &&
        !disableExplosionGrid && !sectionCache.isAllAir()) {
      grid2b.build(sectionCache, center, minY_, maxY_);
      if (allAirBitsetSide != 0 && grid2b.allColumnsLoaded &&
          !grid2b.anyNonAir) {
        const double maxAirDisp = computeMaxAirDisp<float, 0.22500001f>(radius);
        const int reachMinX = floorToInt(center.x - maxAirDisp);
        const int reachMaxX = floorToInt(center.x + maxAirDisp);
        const int reachMinY = floorToInt(center.y - maxAirDisp);
        const int reachMaxY = floorToInt(center.y + maxAirDisp);
        const int reachMinZ = floorToInt(center.z - maxAirDisp);
        const int reachMaxZ = floorToInt(center.z + maxAirDisp);
        if (grid2b.contains(reachMinX, reachMinY, reachMinZ) &&
            grid2b.contains(reachMaxX, reachMaxY, reachMaxZ)) {
          allAirNeedsYBounds = (reachMinY < minY_ || reachMaxY >= maxY_);
          allAirInReach = true;
        }
      }
    }
    const Explosion2BitCache *grid2bPtr = grid2b.valid ? &grid2b : nullptr;

    // 1. ServerExplosion.calculateExplodedPositions (ServerExplosion.java:122-169)
    const auto &steps = explosionSteps();
    if (radius <= 0.0f) {
      for (std::size_t i = 0; i < steps.size(); ++i)
        (void)random.nextFloat();
    } else if (allAirInReach) {
      allAirFastPathHandled = true;
      if (!canTrigger) {
        for (std::size_t i = 0; i < steps.size(); ++i)
          (void)random.nextFloat();
      } else {
        allAirUniqueCount = countAllAirExplodedDispatch<float, 0.22500001f>(
            allAirBitsetSide, allAirNeedsYBounds, center, radius, random, minY_,
            maxY_);
      }
    } else {
      ExplosionPosDeduper deduper;
      const int deduperSide =
          (!disableExplosionGrid && radius <= 4.0f)
              ? 16
              : ((!disableExplosionGrid && radius <= 8.0f) ? 32 : 0);
      deduper.init(centerBlockX, centerBlockY, centerBlockZ, deduperSide);
      constexpr float kImmuneResistanceLoss = (3600000.0f + 0.3f) * 0.3f;
      for (const auto &step : steps) {
        float remainingPower = radius * (0.7f + random.nextFloat() * 0.6f);
        double xp = center.x;
        double yp = center.y;
        double zp = center.z;
        int prevX = std::numeric_limits<int>::min();
        int prevY = std::numeric_limits<int>::min();
        int prevZ = std::numeric_limits<int>::min();
        bool prevImmune = false;
        while (remainingPower > 0.0f) {
          const int blockX = floorToInt(xp);
          const int blockY = floorToInt(yp);
          const int blockZ = floorToInt(zp);
          const bool sameBlock =
              blockX == prevX && blockY == prevY && blockZ == prevZ;
          if (!sameBlock) {
            if (blockY < minY_ || blockY >= maxY_)
              break;
            if (grid2bPtr && grid2bPtr->allColumnsLoaded &&
                grid2bPtr->contains(blockX, blockY, blockZ) &&
                grid2bPtr->get(blockX, blockY, blockZ) == 0u) {
              prevX = blockX;
              prevY = blockY;
              prevZ = blockZ;
              prevImmune = false;
            } else {
              const BlockSection *sec =
                  sectionCache.sectionAt(blockX, blockY, blockZ);
              if (!sec)
                break;
              const BlockState state =
                  sec->hasOnlyAir()
                      ? airState()
                      : BlockState::fromId(sec->get(((blockY & 15) << 8) |
                                                    ((blockZ & 15) << 4) |
                                                    (blockX & 15)));
              prevX = blockX;
              prevY = blockY;
              prevZ = blockZ;
              prevImmune =
                  !state.isAir() &&
                  hasTag(state, BlockTag::BlocksWindChargeExplosions);
            }
          }
          if (prevImmune)
            remainingPower -= kImmuneResistanceLoss;
          if (!sameBlock && remainingPower > 0.0f)
            deduper.insert(blockX, blockY, blockZ, toBlow);
          xp += step.x;
          yp += step.y;
          zp += step.z;
          remainingPower -= 0.22500001f;
        }
      }
      deduperUsedWithoutOverflow = (deduperSide != 0 && !deduper.overflowed);
      if (deduperUsedWithoutOverflow)
        deduper.emitSorted(toBlow);
    }

    // 2. ServerExplosion.hurtEntities (ServerExplosion.java:171-211) BEFORE
    //    interacting with blocks so block triggers cannot change exposure.
    LivingEntity *const indirectSource = indirectExplosionSource(*this, source);
    if (radius >= 1.0e-5f) {
      const double doubleRadius = static_cast<double>(radius) * 2.0;
      const double maxDistSqrGuard =
          doubleRadius * doubleRadius * (1.0 + 1.0e-12);
      const Aabb area{std::floor(center.x - doubleRadius - 1.0),
                      std::floor(center.y - doubleRadius - 1.0),
                      std::floor(center.z - doubleRadius - 1.0),
                      std::floor(center.x + doubleRadius + 1.0) + 1.0,
                      std::floor(center.y + doubleRadius + 1.0) + 1.0,
                      std::floor(center.z + doubleRadius + 1.0) + 1.0};
      for (Entity *entity : entitiesIn(area)) {
        if (!entity || entity == source || entity->isRemoved() ||
            entity->ignoreExplosion(*this, ExplosionInteraction::Trigger,
                                    indirectSource)) {
          continue;
        }
        const double distSqr = entity->distanceToSqr(center);
        if (distSqr > maxDistSqrGuard)
          continue;
        const double dist = std::sqrt(distSqr) / doubleRadius;
        if (dist > 1.0)
          continue;
        const auto *sp = dynamic_cast<const ServerPlayer *>(entity);
        // SimpleExplosionDamageCalculator.getKnockbackMultiplier (SimpleExplosionDamageCalculator.java:49-52)
        const double effectiveMultiplier =
            (sp && sp->flying) ? 0.0 : static_cast<double>(knockbackMultiplier);
        const Vec3 origin = dynamic_cast<PrimedTnt *>(entity)
                                ? entity->position
                                : entity->eyePosition();
        Vec3 dir = origin - center;
        if (dir.lengthSqr() < 1.0e-12)
          dir = {0.0, 1.0, 0.0};
        else
          dir = dir.normalize();
        const double exposure =
            effectiveMultiplier == 0.0
                ? 0.0
                : seenPercent(*this, center, *entity, sectionCache, grid2bPtr);
        double knockbackPower = (1.0 - dist) * exposure * effectiveMultiplier;
        if (const auto *living = dynamic_cast<const LivingEntity *>(entity)) {
          const double res = std::clamp(
              living->attributeValue(AttributeId::ExplosionKnockbackResistance),
              0.0, 1.0);
          knockbackPower *= (1.0 - res);
        }
        const Vec3 knockback = dir * knockbackPower;
        entity->push(knockback);
        if (hasTag(entity->typeName(), EntityTypeTag::RedirectableProjectile)) {
          if (auto *proj = dynamic_cast<Projectile *>(entity)) {
            proj->setOwner(indirectSource);
          }
        } else if (sp && !sp->isSpectator() && (!sp->creative || !sp->flying)) {
          result.hitPlayers.push_back({sp->id, knockback});
        }
        entity->onExplosionHit(*this, source);
      }
    }
  }

  // 3. ServerExplosion.interactWithBlocks (ServerExplosion.java:213-224) AFTER
  //    entity knockback. Respect ServerExplosion.canTriggerBlocks
  //    (ServerExplosion.java:298-304) for breeze wind charges when !mobGriefing.
  if (allAirFastPathHandled) {
    if (canTrigger) {
      for (std::size_t i = allAirUniqueCount; i > 1; --i)
        (void)random.nextInt(static_cast<int>(i));
    }
  } else {
    if (!deduperUsedWithoutOverflow) {
      std::sort(toBlow.begin(), toBlow.end());
      toBlow.erase(std::unique(toBlow.begin(), toBlow.end()), toBlow.end());
    }
    if (canTrigger) {
      for (std::size_t i = toBlow.size(); i > 1; --i) {
        const int swapTo = random.nextInt(static_cast<int>(i));
        std::swap(toBlow[i - 1], toBlow[static_cast<std::size_t>(swapTo)]);
      }
      ExplosionHitContext triggerCtx;
      triggerCtx.interaction = ExplosionBlockInteraction::TriggerBlock;
      triggerCtx.sourceEntity = source;
      for (const Pos pos : toBlow) {
        if (grid2b.valid && grid2b.contains(pos.x, pos.y, pos.z) &&
            grid2b.get(pos.x, pos.y, pos.z) == 0u)
          continue;
        const BlockState::Id stateId =
            sectionCache.getStateId(pos.x, pos.y, pos.z);
        if (stateId == 0)
          continue;
        const BlockState state = BlockState::fromId(stateId);
        if (state.isAir())
          continue;
        ++result.blockCount;
        state.block().onExplosionHit(*this, pos, state, triggerCtx);
      }
    }
  }

  lastExplosionResult_ = result;
  if (observers().explosionObserver)
    observers().explosionObserver(center, radius, result.blockCount);
  return result;
}

} // namespace tuff
