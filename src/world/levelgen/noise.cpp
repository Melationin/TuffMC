#include "tuff/world/levelgen/noise.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace tuff::worldgen {
namespace {

std::pair<int, std::vector<double>>
makeAmplitudesFromOctaveSet(std::span<const int> octaves) {
  if (octaves.empty())
    throw std::invalid_argument("Need some octaves!");
  std::set<int> sorted(octaves.begin(), octaves.end());
  const int lowFreqOctaves = -(*sorted.begin());
  const int highFreqOctaves = *sorted.rbegin();
  const int count = lowFreqOctaves + highFreqOctaves + 1;
  if (count < 1)
    throw std::invalid_argument("Total number of octaves needs to be >= 1");
  std::vector<double> amps(static_cast<std::size_t>(count), 0.0);
  for (int octave : sorted)
    amps[static_cast<std::size_t>(octave + lowFreqOctaves)] = 1.0;
  return {-lowFreqOctaves, std::move(amps)};
}

alignas(32) constexpr double kGradDouble[16][4] = {
    {1.0, 1.0, 0.0, 0.0},  {-1.0, 1.0, 0.0, 0.0},  {1.0, -1.0, 0.0, 0.0},
    {-1.0, -1.0, 0.0, 0.0}, {1.0, 0.0, 1.0, 0.0},  {-1.0, 0.0, 1.0, 0.0},
    {1.0, 0.0, -1.0, 0.0}, {-1.0, 0.0, -1.0, 0.0}, {0.0, 1.0, 1.0, 0.0},
    {0.0, -1.0, 1.0, 0.0}, {0.0, 1.0, -1.0, 0.0},  {0.0, -1.0, -1.0, 0.0},
    {1.0, 1.0, 0.0, 0.0},  {0.0, -1.0, 1.0, 0.0},  {-1.0, 1.0, 0.0, 0.0},
    {0.0, -1.0, -1.0, 0.0},
};

inline double gradDotFast(int hash, double dx, double dy, double dz) noexcept {
  const double *g = kGradDouble[hash & 15];
  return g[0] * dx + g[1] * dy + g[2] * dz;
}

#if defined(__SSE2__)
#if defined(__GNUC__) || defined(__clang__)
#define TUFF_NOISE_ALWAYS_INLINE __attribute__((always_inline)) inline
#else
#define TUFF_NOISE_ALWAYS_INLINE inline
#endif

TUFF_NOISE_ALWAYS_INLINE __m128d lerpPd(__m128d alpha, __m128d p0,
                                        __m128d p1) noexcept {
  return _mm_add_pd(p0, _mm_mul_pd(alpha, _mm_sub_pd(p1, p0)));
}

TUFF_NOISE_ALWAYS_INLINE __m128d smoothstepPd(__m128d x) noexcept {
  const __m128d c6 = _mm_set1_pd(6.0);
  const __m128d c15 = _mm_set1_pd(15.0);
  const __m128d c10 = _mm_set1_pd(10.0);
  const __m128d inner = _mm_sub_pd(_mm_mul_pd(x, c6), c15);
  const __m128d t = _mm_add_pd(_mm_mul_pd(x, inner), c10);
  const __m128d x2 = _mm_mul_pd(x, x);
  const __m128d x3 = _mm_mul_pd(x2, x);
  return _mm_mul_pd(x3, t);
}

// Bit-exact IEEE-754 equivalent to lerp3(xAlpha, yAlpha, zAlpha,
// d000, d100, d010, d110, d001, d101, d011, d111) with Z-paired lanes:
//   v00 = [d000, d001], v10 = [d100, d101],
//   v01 = [d010, d011], v11 = [d110, d111].
// Zero transpose shuffles: X-lerp produces [lx00, lx10] and [lx01, lx11],
// Y-lerp produces [ly0, ly1], final scalar Z-lerp matches vanilla bit-for-bit.
TUFF_NOISE_ALWAYS_INLINE double lerp3ZPairsPd(double xAlpha, double yAlpha,
                                              double zAlpha, __m128d v00,
                                              __m128d v10, __m128d v01,
                                              __m128d v11) noexcept {
  const __m128d vxA = _mm_set1_pd(xAlpha);
  const __m128d x0 = lerpPd(vxA, v00, v10);
  const __m128d x1 = lerpPd(vxA, v01, v11);
  const __m128d vyA = _mm_set1_pd(yAlpha);
  const __m128d zVec = lerpPd(vyA, x0, x1);
  const double z0 = _mm_cvtsd_f64(zVec);
  const double z1 = _mm_cvtsd_f64(_mm_unpackhi_pd(zVec, zVec));
  return z0 + zAlpha * (z1 - z0);
}

TUFF_NOISE_ALWAYS_INLINE void loadNoisePlaneZ(
    const std::uint8_t *p, int x0, int x1, int zf, int yfVal, __m128d vXr,
    __m128d vXr1, __m128d vZrPair, __m128d &xz0, __m128d &gy0, __m128d &xz1,
    __m128d &gy1) noexcept {
  const int xy0 = static_cast<int>(p[static_cast<std::size_t>((x0 + yfVal) & 0xFF)]);
  const int xy1 = static_cast<int>(p[static_cast<std::size_t>((x1 + yfVal) & 0xFF)]);
  const double *g00 =
      kGradDouble[p[static_cast<std::size_t>((xy0 + zf) & 0xFF)] & 15];
  const double *g01 =
      kGradDouble[p[static_cast<std::size_t>((xy0 + zf + 1) & 0xFF)] & 15];
  const double *g10 =
      kGradDouble[p[static_cast<std::size_t>((xy1 + zf) & 0xFF)] & 15];
  const double *g11 =
      kGradDouble[p[static_cast<std::size_t>((xy1 + zf + 1) & 0xFF)] & 15];
  const __m128d a00 = _mm_load_pd(g00);
  const __m128d a01 = _mm_load_pd(g01);
  const __m128d gx0 = _mm_unpacklo_pd(a00, a01);
  gy0 = _mm_unpackhi_pd(a00, a01);
  const __m128d gz0 = _mm_loadh_pd(_mm_load_sd(g00 + 2), g01 + 2);
  xz0 = _mm_add_pd(_mm_mul_pd(gx0, vXr), _mm_mul_pd(gz0, vZrPair));

  const __m128d a10 = _mm_load_pd(g10);
  const __m128d a11 = _mm_load_pd(g11);
  const __m128d gx1 = _mm_unpacklo_pd(a10, a11);
  gy1 = _mm_unpackhi_pd(a10, a11);
  const __m128d gz1 = _mm_loadh_pd(_mm_load_sd(g10 + 2), g11 + 2);
  xz1 = _mm_add_pd(_mm_mul_pd(gx1, vXr1), _mm_mul_pd(gz1, vZrPair));
}

TUFF_NOISE_ALWAYS_INLINE void updateNoisePlanesZ(
    const std::uint8_t *p, int x0, int x1, int zf, int yf, __m128d vXr,
    __m128d vXr1, __m128d vZrPair, int &prevYf, __m128d &xz0_0, __m128d &gy0_0,
    __m128d &xz1_0, __m128d &gy1_0, __m128d &xz0_1, __m128d &gy0_1,
    __m128d &xz1_1, __m128d &gy1_1) noexcept {
  if (yf == prevYf + 1) {
    xz0_0 = xz0_1;
    gy0_0 = gy0_1;
    xz1_0 = xz1_1;
    gy1_0 = gy1_1;
    loadNoisePlaneZ(p, x0, x1, zf, yf + 1, vXr, vXr1, vZrPair, xz0_1, gy0_1,
                    xz1_1, gy1_1);
  } else if (yf == prevYf - 1) {
    xz0_1 = xz0_0;
    gy0_1 = gy0_0;
    xz1_1 = xz1_0;
    gy1_1 = gy1_0;
    loadNoisePlaneZ(p, x0, x1, zf, yf, vXr, vXr1, vZrPair, xz0_0, gy0_0, xz1_0,
                    gy1_0);
  } else {
    loadNoisePlaneZ(p, x0, x1, zf, yf, vXr, vXr1, vZrPair, xz0_0, gy0_0, xz1_0,
                    gy1_0);
    loadNoisePlaneZ(p, x0, x1, zf, yf + 1, vXr, vXr1, vZrPair, xz0_1, gy0_1,
                    xz1_1, gy1_1);
  }
  prevYf = yf;
}

TUFF_NOISE_ALWAYS_INLINE __m128d evalPlaneZVec(
    __m128d xz0_0, __m128d gy0_0, __m128d xz1_0, __m128d gy1_0, __m128d xz0_1,
    __m128d gy0_1, __m128d xz1_1, __m128d gy1_1, __m128d vXAlpha, __m128d vYrA,
    __m128d vYrA1, __m128d vYAlpha) noexcept {
  const __m128d d00 = _mm_add_pd(xz0_0, _mm_mul_pd(gy0_0, vYrA));
  const __m128d d10 = _mm_add_pd(xz1_0, _mm_mul_pd(gy1_0, vYrA));
  const __m128d lx0 = lerpPd(vXAlpha, d00, d10);
  const __m128d d01 = _mm_add_pd(xz0_1, _mm_mul_pd(gy0_1, vYrA1));
  const __m128d d11 = _mm_add_pd(xz1_1, _mm_mul_pd(gy1_1, vYrA1));
  const __m128d lx1 = lerpPd(vXAlpha, d01, d11);
  return lerpPd(vYAlpha, lx0, lx1);
}

TUFF_NOISE_ALWAYS_INLINE double evalPlaneZ(
    __m128d xz0_0, __m128d gy0_0, __m128d xz1_0, __m128d gy1_0, __m128d xz0_1,
    __m128d gy0_1, __m128d xz1_1, __m128d gy1_1, __m128d vXAlpha, double zAlpha,
    double yrAdj, double yAlpha) noexcept {
  const __m128d ly =
      evalPlaneZVec(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1,
                    vXAlpha, _mm_set1_pd(yrAdj), _mm_set1_pd(yrAdj - 1.0),
                    _mm_set1_pd(yAlpha));
  const double ly0 = _mm_cvtsd_f64(ly);
  const double ly1 = _mm_cvtsd_f64(_mm_unpackhi_pd(ly, ly));
  return ly0 + zAlpha * (ly1 - ly0);
}

// Branchless 2-wide floor for finite doubles with |v| < 2^31.
TUFF_NOISE_ALWAYS_INLINE __m128d floorPdInRange(__m128d v,
                                                __m128d vOne) noexcept {
  const __m128i vi = _mm_cvttpd_epi32(v);
  const __m128d vFi = _mm_cvtepi32_pd(vi);
  const __m128d vMask = _mm_cmplt_pd(v, vFi);
  return _mm_sub_pd(vFi, _mm_and_pd(vMask, vOne));
}
#endif

} // namespace

SimplexNoise::SimplexNoise(RandomSource &random) {
  xo_ = random.nextDouble() * 256.0;
  yo_ = random.nextDouble() * 256.0;
  zo_ = random.nextDouble() * 256.0;
  for (int i = 0; i < 256; ++i)
    p_[static_cast<std::size_t>(i)] = i;
  for (int i = 0; i < 256; ++i) {
    const int offset = random.nextInt(256 - i);
    const int tmp = p_[static_cast<std::size_t>(i)];
    p_[static_cast<std::size_t>(i)] = p_[static_cast<std::size_t>(offset + i)];
    p_[static_cast<std::size_t>(offset + i)] = tmp;
  }
}

double SimplexNoise::cornerNoise3D(int index, double x, double y, double z,
                                   double base) const noexcept {
  double t0 = base - x * x - y * y - z * z;
  if (t0 < 0.0)
    return 0.0;
  t0 *= t0;
  return t0 * t0 * dot(kGradient[static_cast<std::size_t>(index)], x, y, z);
}

double SimplexNoise::getValue(double xin, double yin) const noexcept {
  static const double kSqrt3 = std::sqrt(3.0);
  static const double kF2 = 0.5 * (kSqrt3 - 1.0);
  static const double kG2 = (3.0 - kSqrt3) / 6.0;

  const double s = (xin + yin) * kF2;
  const int i = worldgen_math::floorDivInt(xin + s);
  const int j = worldgen_math::floorDivInt(yin + s);
  const double t = static_cast<double>(i + j) * kG2;
  const double X0 = static_cast<double>(i) - t;
  const double Y0 = static_cast<double>(j) - t;
  const double x0 = xin - X0;
  const double y0 = yin - Y0;
  const int i1 = x0 > y0 ? 1 : 0;
  const int j1 = x0 > y0 ? 0 : 1;
  const double x1 = x0 - static_cast<double>(i1) + kG2;
  const double y1 = y0 - static_cast<double>(j1) + kG2;
  const double x2 = x0 - 1.0 + 2.0 * kG2;
  const double y2 = y0 - 1.0 + 2.0 * kG2;
  const int ii = i & 0xFF;
  const int jj = j & 0xFF;
  const int gi0 = perm(ii + perm(jj)) % 12;
  const int gi1 = perm(ii + i1 + perm(jj + j1)) % 12;
  const int gi2 = perm(ii + 1 + perm(jj + 1)) % 12;
  const double n0 = cornerNoise3D(gi0, x0, y0, 0.0, 0.5);
  const double n1 = cornerNoise3D(gi1, x1, y1, 0.0, 0.5);
  const double n2 = cornerNoise3D(gi2, x2, y2, 0.0, 0.5);
  return 70.0 * (n0 + n1 + n2);
}

double SimplexNoise::getValue(double xin, double yin, double zin) const noexcept {
  constexpr double F3 = 0.3333333333333333;
  constexpr double G3 = 0.16666666666666666;
  const double s = (xin + yin + zin) * F3;
  const int i = worldgen_math::floorDivInt(xin + s);
  const int j = worldgen_math::floorDivInt(yin + s);
  const int k = worldgen_math::floorDivInt(zin + s);
  const double t = static_cast<double>(i + j + k) * G3;
  const double x0 = xin - (static_cast<double>(i) - t);
  const double y0 = yin - (static_cast<double>(j) - t);
  const double z0 = zin - (static_cast<double>(k) - t);

  int i1 = 0, j1 = 0, k1 = 0, i2 = 0, j2 = 0, k2 = 0;
  if (x0 >= y0) {
    if (y0 >= z0) {
      i1 = 1;
      i2 = 1;
      j2 = 1;
    } else if (x0 >= z0) {
      i1 = 1;
      i2 = 1;
      k2 = 1;
    } else {
      k1 = 1;
      i2 = 1;
      k2 = 1;
    }
  } else if (y0 < z0) {
    k1 = 1;
    j2 = 1;
    k2 = 1;
  } else if (x0 < z0) {
    j1 = 1;
    j2 = 1;
    k2 = 1;
  } else {
    j1 = 1;
    i2 = 1;
    j2 = 1;
  }

  const double x1 = x0 - static_cast<double>(i1) + G3;
  const double y1 = y0 - static_cast<double>(j1) + G3;
  const double z1 = z0 - static_cast<double>(k1) + G3;
  const double x2 = x0 - static_cast<double>(i2) + 0.3333333333333333;
  const double y2 = y0 - static_cast<double>(j2) + 0.3333333333333333;
  const double z2 = z0 - static_cast<double>(k2) + 0.3333333333333333;
  const double x3 = x0 - 1.0 + 0.5;
  const double y3 = y0 - 1.0 + 0.5;
  const double z3 = z0 - 1.0 + 0.5;

  const int ii = i & 0xFF;
  const int jj = j & 0xFF;
  const int kk = k & 0xFF;
  const int gi0 = perm(ii + perm(jj + perm(kk))) % 12;
  const int gi1 = perm(ii + i1 + perm(jj + j1 + perm(kk + k1))) % 12;
  const int gi2 = perm(ii + i2 + perm(jj + j2 + perm(kk + k2))) % 12;
  const int gi3 = perm(ii + 1 + perm(jj + 1 + perm(kk + 1))) % 12;
  const double n0 = cornerNoise3D(gi0, x0, y0, z0, 0.6);
  const double n1 = cornerNoise3D(gi1, x1, y1, z1, 0.6);
  const double n2 = cornerNoise3D(gi2, x2, y2, z2, 0.6);
  const double n3 = cornerNoise3D(gi3, x3, y3, z3, 0.6);
  return 32.0 * (n0 + n1 + n2 + n3);
}

PerlinSimplexNoise::PerlinSimplexNoise(RandomSource &random,
                                       std::span<const int> octaves) {
  if (octaves.empty())
    throw std::invalid_argument("PerlinSimplexNoise needs some octaves!");
  std::set<int> sorted(octaves.begin(), octaves.end());
  const int lowFreqOctaves = -(*sorted.begin());
  const int highFreqOctaves = *sorted.rbegin();
  const int count = lowFreqOctaves + highFreqOctaves + 1;
  if (count < 1)
    throw std::invalid_argument("Total number of octaves needs to be >= 1");

  SimplexNoise zeroOctave(random);
  const int zeroOctaveIndex = highFreqOctaves;
  noiseLevels_.resize(static_cast<std::size_t>(count));
  if (highFreqOctaves >= 0 && highFreqOctaves < count && sorted.contains(0))
    noiseLevels_[static_cast<std::size_t>(highFreqOctaves)].emplace(zeroOctave);

  for (int i = highFreqOctaves + 1; i < count; ++i) {
    if (i >= 0 && sorted.contains(zeroOctaveIndex - i))
      noiseLevels_[static_cast<std::size_t>(i)].emplace(random);
    else
      random.consumeCount(262);
  }

  if (highFreqOctaves > 0) {
    const std::int64_t positiveSeed = static_cast<std::int64_t>(
        zeroOctave.getValue(zeroOctave.xo(), zeroOctave.yo(), zeroOctave.zo()) *
        9.223372E18F);
    LegacyRandomSource highFreqRandom(positiveSeed);
    for (int i = zeroOctaveIndex - 1; i >= 0; --i) {
      if (i < count && sorted.contains(zeroOctaveIndex - i))
        noiseLevels_[static_cast<std::size_t>(i)].emplace(highFreqRandom);
      else
        highFreqRandom.consumeCount(262);
    }
  }

  highestFreqInputFactor_ = std::pow(2.0, static_cast<double>(highFreqOctaves));
  highestFreqValueFactor_ =
      1.0 / (std::pow(2.0, static_cast<double>(count)) - 1.0);
}

double PerlinSimplexNoise::getValue(double x, double y,
                                    bool useNoiseStart) const noexcept {
  double value = 0.0;
  double factor = highestFreqInputFactor_;
  double valueFactor = highestFreqValueFactor_;
  for (const auto &level : noiseLevels_) {
    if (level) {
      value += level->getValue(x * factor + (useNoiseStart ? level->xo() : 0.0),
                               y * factor + (useNoiseStart ? level->yo() : 0.0)) *
               valueFactor;
    }
    factor /= 2.0;
    valueFactor *= 2.0;
  }
  return value;
}

ImprovedNoise::ImprovedNoise(RandomSource &random) {
  xo_ = random.nextDouble() * 256.0;
  yo_ = random.nextDouble() * 256.0;
  zo_ = random.nextDouble() * 256.0;
  for (int i = 0; i < 256; ++i)
    p_[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
  for (int i = 0; i < 256; ++i) {
    const int offset = random.nextInt(256 - i);
    std::swap(p_[static_cast<std::size_t>(i)],
              p_[static_cast<std::size_t>(i + offset)]);
  }
  yoFloor_ = worldgen_math::floorDivInt(yo_);
  yoFrac_ = yo_ - static_cast<double>(yoFloor_);
  yoAlpha_ = worldgen_math::smoothstep(yoFrac_);
  zoFloor_ = worldgen_math::floorDivInt(zo_);
  zoFrac_ = zo_ - static_cast<double>(zoFloor_);
  zoAlpha_ = worldgen_math::smoothstep(zoFrac_);
}

double ImprovedNoise::noiseNoScale(double _x, double _y,
                                   double _z) const noexcept {
  const double x = _x + xo_;
  const double y = _y + yo_;
  const double z = _z + zo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int yf = worldgen_math::floorDivInt(y);
  const int zf = worldgen_math::floorDivInt(z);
  const double xr = x - static_cast<double>(xf);
  const double yr = y - static_cast<double>(yf);
  const double zr = z - static_cast<double>(zf);
  return sampleAndLerpWithAlphas(xf, yf, zf, xr, yr, zr,
                                 worldgen_math::smoothstep(xr),
                                 worldgen_math::smoothstep(yr),
                                 worldgen_math::smoothstep(zr));
}

double ImprovedNoise::noise(double _x, double _y, double _z, double yScale,
                            double yFudge) const noexcept {
  const double x = _x + xo_;
  const double y = _y + yo_;
  const double z = _z + zo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int yf = worldgen_math::floorDivInt(y);
  const int zf = worldgen_math::floorDivInt(z);
  const double xr = x - static_cast<double>(xf);
  const double yr = y - static_cast<double>(yf);
  const double zr = z - static_cast<double>(zf);
  double yrFudge = 0.0;
  if (yScale != 0.0) {
    const double fudgeLimit = (yFudge >= 0.0 && yFudge < yr) ? yFudge : yr;
    yrFudge = static_cast<double>(worldgen_math::floorDivInt(
                  fudgeLimit / yScale + static_cast<double>(1.0E-7F))) *
              yScale;
  }
  return sampleAndLerp(xf, yf, zf, xr, yr - yrFudge, zr, yr);
}

double ImprovedNoise::noiseXZ(double _x, double _z) const noexcept {
  const double x = _x + xo_;
  const double z = _z + zo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int zf = worldgen_math::floorDivInt(z);
  const double xr = x - static_cast<double>(xf);
  const double zr = z - static_cast<double>(zf);
  return sampleAndLerpWithAlphas(xf, yoFloor_, zf, xr, yoFrac_, zr,
                                 worldgen_math::smoothstep(xr), yoAlpha_,
                                 worldgen_math::smoothstep(zr));
}

double ImprovedNoise::noiseXY(double _x, double _y) const noexcept {
  const double x = _x + xo_;
  const double y = _y + yo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int yf = worldgen_math::floorDivInt(y);
  const double xr = x - static_cast<double>(xf);
  const double yr = y - static_cast<double>(yf);
  return sampleAndLerpWithAlphas(xf, yf, zoFloor_, xr, yr, zoFrac_,
                                 worldgen_math::smoothstep(xr),
                                 worldgen_math::smoothstep(yr), zoAlpha_);
}

void ImprovedNoise::addNoiseColumn(double _x, const double *ys,
                                   std::size_t count, double _z,
                                   double inputFactor, double amplitude,
                                   double valueFactor, double *out,
                                   bool ysNoWrap) const noexcept {
  if (count == 0)
    return;
  const double x = worldgen_math::wrapNoiseCoord(_x * inputFactor) + xo_;
  const double z = worldgen_math::wrapNoiseCoord(_z * inputFactor) + zo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int zf = worldgen_math::floorDivInt(z);
  const double xr = x - static_cast<double>(xf);
  const double zr = z - static_cast<double>(zf);
  const double xr1 = xr - 1.0;
  const double zr1 = zr - 1.0;
#if defined(__SSE2__)
  const __m128d vXZA = smoothstepPd(_mm_set_pd(zr, xr));
  const double xAlpha = _mm_cvtsd_f64(vXZA);
  const double zAlpha = _mm_cvtsd_f64(_mm_unpackhi_pd(vXZA, vXZA));
#else
  const double xAlpha = worldgen_math::smoothstep(xr);
  const double zAlpha = worldgen_math::smoothstep(zr);
#endif
  const int x0 = perm(xf);
  const int x1 = perm(xf + 1);
  const bool ampIsOne = (amplitude == 1.0);

#if defined(__SSE2__)
  const __m128d vXr = _mm_set1_pd(xr);
  const __m128d vXr1 = _mm_set1_pd(xr1);
  const __m128d vZrPair = _mm_set_pd(zr1, zr);
  const __m128d vXAlpha = _mm_set1_pd(xAlpha);
  const std::uint8_t *const permPtr = p_.data();

  // Sentinel outside wrapNoiseCoord range (|yf| < 1.7e7) and safe for prevYf±1.
  int prevYf = std::numeric_limits<int>::min() + 2;
  __m128d xz0_0 = _mm_setzero_pd(), gy0_0 = _mm_setzero_pd();
  __m128d xz1_0 = _mm_setzero_pd(), gy1_0 = _mm_setzero_pd();
  __m128d xz0_1 = _mm_setzero_pd(), gy0_1 = _mm_setzero_pd();
  __m128d xz1_1 = _mm_setzero_pd(), gy1_1 = _mm_setzero_pd();

  if (ysNoWrap) [[likely]] {
    const __m128d vOne = _mm_set1_pd(1.0);
    const __m128d vFactor = _mm_set1_pd(inputFactor);
    const __m128d vYo = _mm_set1_pd(yo_);
    const __m128d vZAlpha = _mm_set1_pd(zAlpha);
    const __m128d vValFactor = _mm_set1_pd(valueFactor);
    const __m128d vAmp = _mm_set1_pd(amplitude);
    std::size_t j = 0;
    if (ampIsOne) {
      for (; j + 1 < count; j += 2) {
        const __m128d vY =
            _mm_add_pd(_mm_mul_pd(_mm_loadu_pd(ys + j), vFactor), vYo);
        const __m128d vFloor = floorPdInRange(vY, vOne);
        const __m128d vYr = _mm_sub_pd(vY, vFloor);
        const __m128d vYr1 = _mm_sub_pd(vYr, vOne);
        const __m128d vYAlpha = smoothstepPd(vYr);
        const __m128i vYf = _mm_cvttpd_epi32(vFloor);
        const int yf0 = _mm_cvtsi128_si32(vYf);
        const int yf1 = _mm_cvtsi128_si32(_mm_srli_si128(vYf, 4));
        if (yf0 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf0, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyA = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpacklo_pd(vYr, vYr), _mm_unpacklo_pd(vYr1, vYr1),
            _mm_unpacklo_pd(vYAlpha, vYAlpha));
        if (yf1 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf1, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyB = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpackhi_pd(vYr, vYr), _mm_unpackhi_pd(vYr1, vYr1),
            _mm_unpackhi_pd(vYAlpha, vYAlpha));
        const __m128d nv = lerpPd(vZAlpha, _mm_unpacklo_pd(lyA, lyB),
                                  _mm_unpackhi_pd(lyA, lyB));
        const __m128d scaled = _mm_mul_pd(nv, vValFactor);
        _mm_storeu_pd(out + j, _mm_add_pd(_mm_loadu_pd(out + j), scaled));
      }
      if (j < count) {
        const double y = ys[j] * inputFactor + yo_;
        const int yf = worldgen_math::floorDivInt(y);
        const double yr = y - static_cast<double>(yf);
        if (yf != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const double yAlpha = worldgen_math::smoothstep(yr);
        const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                     xz1_1, gy1_1, vXAlpha, zAlpha, yr, yAlpha);
        out[j] += nv * valueFactor;
      }
    } else {
      for (; j + 1 < count; j += 2) {
        const __m128d vY =
            _mm_add_pd(_mm_mul_pd(_mm_loadu_pd(ys + j), vFactor), vYo);
        const __m128d vFloor = floorPdInRange(vY, vOne);
        const __m128d vYr = _mm_sub_pd(vY, vFloor);
        const __m128d vYr1 = _mm_sub_pd(vYr, vOne);
        const __m128d vYAlpha = smoothstepPd(vYr);
        const __m128i vYf = _mm_cvttpd_epi32(vFloor);
        const int yf0 = _mm_cvtsi128_si32(vYf);
        const int yf1 = _mm_cvtsi128_si32(_mm_srli_si128(vYf, 4));
        if (yf0 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf0, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyA = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpacklo_pd(vYr, vYr), _mm_unpacklo_pd(vYr1, vYr1),
            _mm_unpacklo_pd(vYAlpha, vYAlpha));
        if (yf1 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf1, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyB = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpackhi_pd(vYr, vYr), _mm_unpackhi_pd(vYr1, vYr1),
            _mm_unpackhi_pd(vYAlpha, vYAlpha));
        const __m128d nv = lerpPd(vZAlpha, _mm_unpacklo_pd(lyA, lyB),
                                  _mm_unpackhi_pd(lyA, lyB));
        const __m128d scaled = _mm_mul_pd(_mm_mul_pd(vAmp, nv), vValFactor);
        _mm_storeu_pd(out + j, _mm_add_pd(_mm_loadu_pd(out + j), scaled));
      }
      if (j < count) {
        const double y = ys[j] * inputFactor + yo_;
        const int yf = worldgen_math::floorDivInt(y);
        const double yr = y - static_cast<double>(yf);
        if (yf != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const double yAlpha = worldgen_math::smoothstep(yr);
        const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                     xz1_1, gy1_1, vXAlpha, zAlpha, yr, yAlpha);
        out[j] += (amplitude * nv) * valueFactor;
      }
    }
  } else {
    for (std::size_t j = 0; j < count; ++j) {
      const double y = worldgen_math::wrapNoiseCoord(ys[j] * inputFactor) + yo_;
      const int yf = worldgen_math::floorDivInt(y);
      const double yr = y - static_cast<double>(yf);
      if (yf != prevYf) {
        updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair, prevYf,
                           xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1,
                           gy1_1);
      }
      const double yAlpha = worldgen_math::smoothstep(yr);
      const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                   xz1_1, gy1_1, vXAlpha, zAlpha, yr, yAlpha);
      out[j] += ampIsOne ? (nv * valueFactor) : ((amplitude * nv) * valueFactor);
    }
  }
#else
  auto loadPlane = [&](int yfVal, double &xz00, double &gy00, double &xz10,
                       double &gy10, double &xz01, double &gy01, double &xz11,
                       double &gy11) noexcept {
    const int xy0 = perm(x0 + yfVal);
    const int xy1 = perm(x1 + yfVal);
    const double *g00 = kGradDouble[perm(xy0 + zf) & 15];
    const double *g10 = kGradDouble[perm(xy1 + zf) & 15];
    const double *g01 = kGradDouble[perm(xy0 + zf + 1) & 15];
    const double *g11 = kGradDouble[perm(xy1 + zf + 1) & 15];
    xz00 = g00[0] * xr + g00[2] * zr;
    gy00 = g00[1];
    xz10 = g10[0] * xr1 + g10[2] * zr;
    gy10 = g10[1];
    xz01 = g01[0] * xr + g01[2] * zr1;
    gy01 = g01[1];
    xz11 = g11[0] * xr1 + g11[2] * zr1;
    gy11 = g11[1];
  };

  bool havePrev = false;
  int prevYf = 0;
  double xz000 = 0.0, gy000 = 0.0, xz100 = 0.0, gy100 = 0.0;
  double xz001 = 0.0, gy001 = 0.0, xz101 = 0.0, gy101 = 0.0;
  double xz010 = 0.0, gy010 = 0.0, xz110 = 0.0, gy110 = 0.0;
  double xz011 = 0.0, gy011 = 0.0, xz111 = 0.0, gy111 = 0.0;

  for (std::size_t j = 0; j < count; ++j) {
    const double yRaw = ys[j] * inputFactor;
    const double y =
        (ysNoWrap ? yRaw : worldgen_math::wrapNoiseCoord(yRaw)) + yo_;
    const int yf = worldgen_math::floorDivInt(y);
    const double yr = y - static_cast<double>(yf);
    const double yr1 = yr - 1.0;
    if (!havePrev || yf != prevYf) {
      if (havePrev && yf == prevYf + 1) {
        xz000 = xz010; gy000 = gy010; xz100 = xz110; gy100 = gy110;
        xz001 = xz011; gy001 = gy011; xz101 = xz111; gy101 = gy111;
        loadPlane(yf + 1, xz010, gy010, xz110, gy110, xz011, gy011, xz111,
                  gy111);
      } else if (havePrev && yf == prevYf - 1) {
        xz010 = xz000; gy010 = gy000; xz110 = xz100; gy110 = gy100;
        xz011 = xz001; gy011 = gy001; xz111 = xz101; gy111 = gy101;
        loadPlane(yf, xz000, gy000, xz100, gy100, xz001, gy001, xz101, gy101);
      } else {
        loadPlane(yf, xz000, gy000, xz100, gy100, xz001, gy001, xz101, gy101);
        loadPlane(yf + 1, xz010, gy010, xz110, gy110, xz011, gy011, xz111,
                  gy111);
      }
      havePrev = true;
      prevYf = yf;
    }
    const double yAlpha = worldgen_math::smoothstep(yr);
    const double d000 = xz000 + gy000 * yr;
    const double d100 = xz100 + gy100 * yr;
    const double d010 = xz010 + gy010 * yr1;
    const double d110 = xz110 + gy110 * yr1;
    const double d001 = xz001 + gy001 * yr;
    const double d101 = xz101 + gy101 * yr;
    const double d011 = xz011 + gy011 * yr1;
    const double d111 = xz111 + gy111 * yr1;
    const double nv = worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, d000, d100,
                                           d010, d110, d001, d101, d011, d111);
    out[j] += ampIsOne ? (nv * valueFactor) : ((amplitude * nv) * valueFactor);
  }
#endif
}

void ImprovedNoise::addNoiseColumnSmeared(double _x, const double *ys,
                                          std::size_t count, double _z,
                                          double powFactor, double yScale,
                                          double invPow, double *out,
                                          bool ysNoWrap) const noexcept {
  if (count == 0)
    return;
  const double x = worldgen_math::wrapNoiseCoord(_x * powFactor) + xo_;
  const double z = worldgen_math::wrapNoiseCoord(_z * powFactor) + zo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int zf = worldgen_math::floorDivInt(z);
  const double xr = x - static_cast<double>(xf);
  const double zr = z - static_cast<double>(zf);
  const double xr1 = xr - 1.0;
  const double zr1 = zr - 1.0;
#if defined(__SSE2__)
  const __m128d vXZA = smoothstepPd(_mm_set_pd(zr, xr));
  const double xAlpha = _mm_cvtsd_f64(vXZA);
  const double zAlpha = _mm_cvtsd_f64(_mm_unpackhi_pd(vXZA, vXZA));
#else
  const double xAlpha = worldgen_math::smoothstep(xr);
  const double zAlpha = worldgen_math::smoothstep(zr);
#endif
  const int x0 = perm(xf);
  const int x1 = perm(xf + 1);
  // Since 0 <= fudgeLimit <= yr < 1.0, whenever yScale >= 1.0001 we have
  // 0 <= fudgeLimit / yScale + 1e-7 < 1.0, so floorDivInt(...) == 0 and
  // yrFudge == 0.0 identically — skipping divsd on 10/16 BlendedNoise octaves.
  const bool hasEffectiveYScale = (yScale != 0.0) && !(yScale >= 1.0001);
  constexpr double kEps = static_cast<double>(1.0E-7F);

#if defined(__SSE2__)
  const __m128d vXr = _mm_set1_pd(xr);
  const __m128d vXr1 = _mm_set1_pd(xr1);
  const __m128d vZrPair = _mm_set_pd(zr1, zr);
  const __m128d vXAlpha = _mm_set1_pd(xAlpha);
  const std::uint8_t *const permPtr = p_.data();

  // Sentinel outside wrapNoiseCoord range (|yf| < 1.7e7) and safe for prevYf±1.
  int prevYf = std::numeric_limits<int>::min() + 2;
  __m128d xz0_0 = _mm_setzero_pd(), gy0_0 = _mm_setzero_pd();
  __m128d xz1_0 = _mm_setzero_pd(), gy1_0 = _mm_setzero_pd();
  __m128d xz0_1 = _mm_setzero_pd(), gy0_1 = _mm_setzero_pd();
  __m128d xz1_1 = _mm_setzero_pd(), gy1_1 = _mm_setzero_pd();

  if (ysNoWrap) [[likely]] {
    const __m128d vOne = _mm_set1_pd(1.0);
    const __m128d vPow = _mm_set1_pd(powFactor);
    const __m128d vYo = _mm_set1_pd(yo_);
    const __m128d vZAlpha = _mm_set1_pd(zAlpha);
    const __m128d vInvPow = _mm_set1_pd(invPow);
    std::size_t j = 0;
    if (!hasEffectiveYScale) {
      for (; j + 1 < count; j += 2) {
        const __m128d vY =
            _mm_add_pd(_mm_mul_pd(_mm_loadu_pd(ys + j), vPow), vYo);
        const __m128d vFloor = floorPdInRange(vY, vOne);
        const __m128d vYr = _mm_sub_pd(vY, vFloor);
        const __m128d vYr1 = _mm_sub_pd(vYr, vOne);
        const __m128d vYAlpha = smoothstepPd(vYr);
        const __m128i vYf = _mm_cvttpd_epi32(vFloor);
        const int yf0 = _mm_cvtsi128_si32(vYf);
        const int yf1 = _mm_cvtsi128_si32(_mm_srli_si128(vYf, 4));
        if (yf0 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf0, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyA = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpacklo_pd(vYr, vYr), _mm_unpacklo_pd(vYr1, vYr1),
            _mm_unpacklo_pd(vYAlpha, vYAlpha));
        if (yf1 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf1, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyB = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpackhi_pd(vYr, vYr), _mm_unpackhi_pd(vYr1, vYr1),
            _mm_unpackhi_pd(vYAlpha, vYAlpha));
        const __m128d nv = lerpPd(vZAlpha, _mm_unpacklo_pd(lyA, lyB),
                                  _mm_unpackhi_pd(lyA, lyB));
        _mm_storeu_pd(out + j,
                      _mm_add_pd(_mm_loadu_pd(out + j),
                                 _mm_mul_pd(nv, vInvPow)));
      }
      if (j < count) {
        const double y = ys[j] * powFactor + yo_;
        const int yf = worldgen_math::floorDivInt(y);
        const double yr = y - static_cast<double>(yf);
        if (yf != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const double yAlpha = worldgen_math::smoothstep(yr);
        const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                     xz1_1, gy1_1, vXAlpha, zAlpha, yr, yAlpha);
        out[j] += nv * invPow;
      }
    } else if (yScale >= 1e-6) [[likely]] {
      const __m128d vZero = _mm_setzero_pd();
      const __m128d vYScale = _mm_set1_pd(yScale);
      const __m128d vEps = _mm_set1_pd(kEps);
      for (; j + 1 < count; j += 2) {
        const __m128d vYRaw = _mm_mul_pd(_mm_loadu_pd(ys + j), vPow);
        const __m128d vY = _mm_add_pd(vYRaw, vYo);
        const __m128d vFloor = floorPdInRange(vY, vOne);
        const __m128d vYr = _mm_sub_pd(vY, vFloor);
        const __m128d vUseRaw =
            _mm_and_pd(_mm_cmpge_pd(vYRaw, vZero), _mm_cmplt_pd(vYRaw, vYr));
        const __m128d vFudgeLimit =
            _mm_or_pd(_mm_and_pd(vUseRaw, vYRaw), _mm_andnot_pd(vUseRaw, vYr));
        const __m128d vQ = _mm_add_pd(_mm_div_pd(vFudgeLimit, vYScale), vEps);
        const __m128d vYrFudge =
            _mm_mul_pd(floorPdInRange(vQ, vOne), vYScale);
        const __m128d vYrAdj = _mm_sub_pd(vYr, vYrFudge);
        const __m128d vYrAdj1 = _mm_sub_pd(vYrAdj, vOne);
        const __m128d vYAlpha = smoothstepPd(vYr);
        const __m128i vYf = _mm_cvttpd_epi32(vFloor);
        const int yf0 = _mm_cvtsi128_si32(vYf);
        const int yf1 = _mm_cvtsi128_si32(_mm_srli_si128(vYf, 4));
        if (yf0 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf0, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyA = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpacklo_pd(vYrAdj, vYrAdj), _mm_unpacklo_pd(vYrAdj1, vYrAdj1),
            _mm_unpacklo_pd(vYAlpha, vYAlpha));
        if (yf1 != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf1, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const __m128d lyB = evalPlaneZVec(
            xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1, gy1_1, vXAlpha,
            _mm_unpackhi_pd(vYrAdj, vYrAdj), _mm_unpackhi_pd(vYrAdj1, vYrAdj1),
            _mm_unpackhi_pd(vYAlpha, vYAlpha));
        const __m128d nv = lerpPd(vZAlpha, _mm_unpacklo_pd(lyA, lyB),
                                  _mm_unpackhi_pd(lyA, lyB));
        _mm_storeu_pd(out + j,
                      _mm_add_pd(_mm_loadu_pd(out + j),
                                 _mm_mul_pd(nv, vInvPow)));
      }
      if (j < count) {
        const double yRaw = ys[j] * powFactor;
        const double y = yRaw + yo_;
        const int yf = worldgen_math::floorDivInt(y);
        const double yr = y - static_cast<double>(yf);
        const double fudgeLimit = (yRaw >= 0.0 && yRaw < yr) ? yRaw : yr;
        const double yrFudge =
            static_cast<double>(
                worldgen_math::floorDivInt(fudgeLimit / yScale + kEps)) *
            yScale;
        const double yrAdj = yr - yrFudge;
        if (yf != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const double yAlpha = worldgen_math::smoothstep(yr);
        const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                     xz1_1, gy1_1, vXAlpha, zAlpha, yrAdj,
                                     yAlpha);
        out[j] += nv * invPow;
      }
    } else {
      for (std::size_t jj = 0; jj < count; ++jj) {
        const double yRaw = ys[jj] * powFactor;
        const double y = yRaw + yo_;
        const int yf = worldgen_math::floorDivInt(y);
        const double yr = y - static_cast<double>(yf);
        const double fudgeLimit = (yRaw >= 0.0 && yRaw < yr) ? yRaw : yr;
        const double yrFudge =
            static_cast<double>(
                worldgen_math::floorDivInt(fudgeLimit / yScale + kEps)) *
            yScale;
        const double yrAdj = yr - yrFudge;
        if (yf != prevYf) {
          updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair,
                             prevYf, xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                             xz1_1, gy1_1);
        }
        const double yAlpha = worldgen_math::smoothstep(yr);
        const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                     xz1_1, gy1_1, vXAlpha, zAlpha, yrAdj,
                                     yAlpha);
        out[jj] += nv * invPow;
      }
    }
  } else {
    for (std::size_t j = 0; j < count; ++j) {
      const double yRaw = ys[j] * powFactor;
      const double y = worldgen_math::wrapNoiseCoord(yRaw) + yo_;
      const int yf = worldgen_math::floorDivInt(y);
      const double yr = y - static_cast<double>(yf);
      double yrAdj = yr;
      if (hasEffectiveYScale) {
        const double fudgeLimit = (yRaw >= 0.0 && yRaw < yr) ? yRaw : yr;
        const double yrFudge =
            static_cast<double>(
                worldgen_math::floorDivInt(fudgeLimit / yScale + kEps)) *
            yScale;
        yrAdj = yr - yrFudge;
      }
      if (yf != prevYf) {
        updateNoisePlanesZ(permPtr, x0, x1, zf, yf, vXr, vXr1, vZrPair, prevYf,
                           xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1, xz1_1,
                           gy1_1);
      }
      const double yAlpha = worldgen_math::smoothstep(yr);
      const double nv = evalPlaneZ(xz0_0, gy0_0, xz1_0, gy1_0, xz0_1, gy0_1,
                                   xz1_1, gy1_1, vXAlpha, zAlpha, yrAdj,
                                   yAlpha);
      out[j] += nv * invPow;
    }
  }
#else
  auto loadPlane = [&](int yfVal, double &xz00, double &gy00, double &xz10,
                       double &gy10, double &xz01, double &gy01, double &xz11,
                       double &gy11) noexcept {
    const int xy0 = perm(x0 + yfVal);
    const int xy1 = perm(x1 + yfVal);
    const double *g00 = kGradDouble[perm(xy0 + zf) & 15];
    const double *g10 = kGradDouble[perm(xy1 + zf) & 15];
    const double *g01 = kGradDouble[perm(xy0 + zf + 1) & 15];
    const double *g11 = kGradDouble[perm(xy1 + zf + 1) & 15];
    xz00 = g00[0] * xr + g00[2] * zr;
    gy00 = g00[1];
    xz10 = g10[0] * xr1 + g10[2] * zr;
    gy10 = g10[1];
    xz01 = g01[0] * xr + g01[2] * zr1;
    gy01 = g01[1];
    xz11 = g11[0] * xr1 + g11[2] * zr1;
    gy11 = g11[1];
  };

  bool havePrev = false;
  int prevYf = 0;
  double xz000 = 0.0, gy000 = 0.0, xz100 = 0.0, gy100 = 0.0;
  double xz001 = 0.0, gy001 = 0.0, xz101 = 0.0, gy101 = 0.0;
  double xz010 = 0.0, gy010 = 0.0, xz110 = 0.0, gy110 = 0.0;
  double xz011 = 0.0, gy011 = 0.0, xz111 = 0.0, gy111 = 0.0;

  for (std::size_t j = 0; j < count; ++j) {
    const double yRaw = ys[j] * powFactor;
    const double y =
        (ysNoWrap ? yRaw : worldgen_math::wrapNoiseCoord(yRaw)) + yo_;
    const int yf = worldgen_math::floorDivInt(y);
    const double yr = y - static_cast<double>(yf);
    double yrAdj = yr;
    if (hasEffectiveYScale) {
      const double fudgeLimit = (yRaw >= 0.0 && yRaw < yr) ? yRaw : yr;
      const double yrFudge =
          static_cast<double>(
              worldgen_math::floorDivInt(fudgeLimit / yScale + kEps)) *
          yScale;
      yrAdj = yr - yrFudge;
    }
    if (!havePrev || yf != prevYf) {
      if (havePrev && yf == prevYf + 1) {
        xz000 = xz010; gy000 = gy010; xz100 = xz110; gy100 = gy110;
        xz001 = xz011; gy001 = gy011; xz101 = xz111; gy101 = gy111;
        loadPlane(yf + 1, xz010, gy010, xz110, gy110, xz011, gy011, xz111,
                  gy111);
      } else if (havePrev && yf == prevYf - 1) {
        xz010 = xz000; gy010 = gy000; xz110 = xz100; gy110 = gy100;
        xz011 = xz001; gy011 = gy001; xz111 = xz101; gy111 = gy101;
        loadPlane(yf, xz000, gy000, xz100, gy100, xz001, gy001, xz101, gy101);
      } else {
        loadPlane(yf, xz000, gy000, xz100, gy100, xz001, gy001, xz101, gy101);
        loadPlane(yf + 1, xz010, gy010, xz110, gy110, xz011, gy011, xz111,
                  gy111);
      }
      havePrev = true;
      prevYf = yf;
    }
    const double yrAdj1 = yrAdj - 1.0;
    const double yAlpha = worldgen_math::smoothstep(yr);
    const double d000 = xz000 + gy000 * yrAdj;
    const double d100 = xz100 + gy100 * yrAdj;
    const double d010 = xz010 + gy010 * yrAdj1;
    const double d110 = xz110 + gy110 * yrAdj1;
    const double d001 = xz001 + gy001 * yrAdj;
    const double d101 = xz101 + gy101 * yrAdj;
    const double d011 = xz011 + gy011 * yrAdj1;
    const double d111 = xz111 + gy111 * yrAdj1;
    const double nv = worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, d000, d100,
                                           d010, d110, d001, d101, d011, d111);
    out[j] += nv * invPow;
  }
#endif
}

double ImprovedNoise::noiseWithDerivative(
    double _x, double _y, double _z,
    std::array<double, 3> &derivativeOut) const noexcept {
  const double x = _x + xo_;
  const double y = _y + yo_;
  const double z = _z + zo_;
  const int xf = worldgen_math::floorDivInt(x);
  const int yf = worldgen_math::floorDivInt(y);
  const int zf = worldgen_math::floorDivInt(z);
  const double xr = x - static_cast<double>(xf);
  const double yr = y - static_cast<double>(yf);
  const double zr = z - static_cast<double>(zf);
  return sampleWithDerivative(xf, yf, zf, xr, yr, zr, derivativeOut);
}

double ImprovedNoise::sampleAndLerpWithAlphas(int x, int y, int z, double xr,
                                              double yr, double zr,
                                              double xAlpha, double yAlpha,
                                              double zAlpha) const noexcept {
  const int x0 = perm(x);
  const int x1 = perm(x + 1);
  const int xy00 = perm(x0 + y);
  const int xy01 = perm(x0 + y + 1);
  const int xy10 = perm(x1 + y);
  const int xy11 = perm(x1 + y + 1);
  const double xr1 = xr - 1.0;
  const double yr1 = yr - 1.0;
  const double zr1 = zr - 1.0;
#if defined(__SSE2__)
  const double *g000 = kGradDouble[perm(xy00 + z) & 15];
  const double *g100 = kGradDouble[perm(xy10 + z) & 15];
  const double *g010 = kGradDouble[perm(xy01 + z) & 15];
  const double *g110 = kGradDouble[perm(xy11 + z) & 15];
  const double *g001 = kGradDouble[perm(xy00 + z + 1) & 15];
  const double *g101 = kGradDouble[perm(xy10 + z + 1) & 15];
  const double *g011 = kGradDouble[perm(xy01 + z + 1) & 15];
  const double *g111 = kGradDouble[perm(xy11 + z + 1) & 15];
  const __m128d vXr = _mm_set1_pd(xr);
  const __m128d vXr1 = _mm_set1_pd(xr1);
  const __m128d vYr = _mm_set1_pd(yr);
  const __m128d vYr1 = _mm_set1_pd(yr1);
  const __m128d vZrPair = _mm_set_pd(zr1, zr);
  auto dotPair = [](const double *ga, const double *gb, __m128d vx, __m128d vy,
                    __m128d vz) noexcept -> __m128d {
    const __m128d a01 = _mm_load_pd(ga);
    const __m128d b01 = _mm_load_pd(gb);
    const __m128d gx = _mm_unpacklo_pd(a01, b01);
    const __m128d gy = _mm_unpackhi_pd(a01, b01);
    const __m128d gz = _mm_loadh_pd(_mm_load_sd(ga + 2), gb + 2);
    return _mm_add_pd(_mm_add_pd(_mm_mul_pd(gx, vx), _mm_mul_pd(gy, vy)),
                      _mm_mul_pd(gz, vz));
  };
  const __m128d v00 = dotPair(g000, g001, vXr, vYr, vZrPair);
  const __m128d v10 = dotPair(g100, g101, vXr1, vYr, vZrPair);
  const __m128d v01 = dotPair(g010, g011, vXr, vYr1, vZrPair);
  const __m128d v11 = dotPair(g110, g111, vXr1, vYr1, vZrPair);
  return lerp3ZPairsPd(xAlpha, yAlpha, zAlpha, v00, v10, v01, v11);
#else
  const double d000 = gradDotFast(perm(xy00 + z), xr, yr, zr);
  const double d100 = gradDotFast(perm(xy10 + z), xr1, yr, zr);
  const double d010 = gradDotFast(perm(xy01 + z), xr, yr1, zr);
  const double d110 = gradDotFast(perm(xy11 + z), xr1, yr1, zr);
  const double d001 = gradDotFast(perm(xy00 + z + 1), xr, yr, zr1);
  const double d101 = gradDotFast(perm(xy10 + z + 1), xr1, yr, zr1);
  const double d011 = gradDotFast(perm(xy01 + z + 1), xr, yr1, zr1);
  const double d111 = gradDotFast(perm(xy11 + z + 1), xr1, yr1, zr1);
  return worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, d000, d100, d010, d110,
                              d001, d101, d011, d111);
#endif
}

double ImprovedNoise::sampleAndLerp(int x, int y, int z, double xr, double yr,
                                    double zr,
                                    double yrOriginal) const noexcept {
  return sampleAndLerpWithAlphas(x, y, z, xr, yr, zr,
                                 worldgen_math::smoothstep(xr),
                                 worldgen_math::smoothstep(yrOriginal),
                                 worldgen_math::smoothstep(zr));
}

double ImprovedNoise::sampleWithDerivative(
    int x, int y, int z, double xr, double yr, double zr,
    std::array<double, 3> &derivativeOut) const noexcept {
  const int x0 = perm(x);
  const int x1 = perm(x + 1);
  const int xy00 = perm(x0 + y);
  const int xy01 = perm(x0 + y + 1);
  const int xy10 = perm(x1 + y);
  const int xy11 = perm(x1 + y + 1);
  const auto &g000 =
      SimplexNoise::kGradient[static_cast<std::size_t>(perm(xy00 + z) & 15)];
  const auto &g100 =
      SimplexNoise::kGradient[static_cast<std::size_t>(perm(xy10 + z) & 15)];
  const auto &g010 =
      SimplexNoise::kGradient[static_cast<std::size_t>(perm(xy01 + z) & 15)];
  const auto &g110 =
      SimplexNoise::kGradient[static_cast<std::size_t>(perm(xy11 + z) & 15)];
  const auto &g001 = SimplexNoise::kGradient[static_cast<std::size_t>(
      perm(xy00 + z + 1) & 15)];
  const auto &g101 = SimplexNoise::kGradient[static_cast<std::size_t>(
      perm(xy10 + z + 1) & 15)];
  const auto &g011 = SimplexNoise::kGradient[static_cast<std::size_t>(
      perm(xy01 + z + 1) & 15)];
  const auto &g111 = SimplexNoise::kGradient[static_cast<std::size_t>(
      perm(xy11 + z + 1) & 15)];

  const double d000 = SimplexNoise::dot(g000, xr, yr, zr);
  const double d100 = SimplexNoise::dot(g100, xr - 1.0, yr, zr);
  const double d010 = SimplexNoise::dot(g010, xr, yr - 1.0, zr);
  const double d110 = SimplexNoise::dot(g110, xr - 1.0, yr - 1.0, zr);
  const double d001 = SimplexNoise::dot(g001, xr, yr, zr - 1.0);
  const double d101 = SimplexNoise::dot(g101, xr - 1.0, yr, zr - 1.0);
  const double d011 = SimplexNoise::dot(g011, xr, yr - 1.0, zr - 1.0);
  const double d111 = SimplexNoise::dot(g111, xr - 1.0, yr - 1.0, zr - 1.0);

  const double xAlpha = worldgen_math::smoothstep(xr);
  const double yAlpha = worldgen_math::smoothstep(yr);
  const double zAlpha = worldgen_math::smoothstep(zr);
  const double d1x = worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, g000[0],
                                          g100[0], g010[0], g110[0], g001[0],
                                          g101[0], g011[0], g111[0]);
  const double d1y = worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, g000[1],
                                          g100[1], g010[1], g110[1], g001[1],
                                          g101[1], g011[1], g111[1]);
  const double d1z = worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, g000[2],
                                          g100[2], g010[2], g110[2], g001[2],
                                          g101[2], g011[2], g111[2]);
  const double d2x = worldgen_math::lerp2(yAlpha, zAlpha, d100 - d000,
                                          d110 - d010, d101 - d001, d111 - d011);
  const double d2y = worldgen_math::lerp2(zAlpha, xAlpha, d010 - d000,
                                          d011 - d001, d110 - d100, d111 - d101);
  const double d2z = worldgen_math::lerp2(xAlpha, yAlpha, d001 - d000,
                                          d101 - d100, d011 - d010, d111 - d110);
  derivativeOut[0] += d1x + worldgen_math::smoothstepDerivative(xr) * d2x;
  derivativeOut[1] += d1y + worldgen_math::smoothstepDerivative(yr) * d2y;
  derivativeOut[2] += d1z + worldgen_math::smoothstepDerivative(zr) * d2z;
  return worldgen_math::lerp3(xAlpha, yAlpha, zAlpha, d000, d100, d010, d110,
                              d001, d101, d011, d111);
}

PerlinNoise::PerlinNoise(RandomSource &random, int firstOctave,
                         std::vector<double> amplitudes,
                         bool useNewInitialization)
    : firstOctave_(firstOctave), amplitudes_(std::move(amplitudes)) {
  const int octaves = static_cast<int>(amplitudes_.size());
  const int zeroOctaveIndex = -firstOctave_;
  noiseLevels_.resize(static_cast<std::size_t>(octaves));
  if (useNewInitialization) {
    PositionalRandomFactory positional = random.forkPositional();
    char nameBuf[32] = "octave_";
    for (int i = 0; i < octaves; ++i) {
      if (amplitudes_[static_cast<std::size_t>(i)] != 0.0) {
        const int octave = firstOctave_ + i;
        auto [ptr, ec] =
            std::to_chars(nameBuf + 7, nameBuf + sizeof(nameBuf), octave);
        (void)ec;
        AnyRandomSource rng = positional.fromHashOf(
            std::string_view(nameBuf, static_cast<std::size_t>(ptr - nameBuf)));
        noiseLevels_[static_cast<std::size_t>(i)].emplace(rng);
      }
    }
  } else {
    ImprovedNoise zeroOctave(random);
    if (zeroOctaveIndex >= 0 && zeroOctaveIndex < octaves) {
      if (amplitudes_[static_cast<std::size_t>(zeroOctaveIndex)] != 0.0) {
        noiseLevels_[static_cast<std::size_t>(zeroOctaveIndex)] = zeroOctave;
      }
    }
    for (int ix = zeroOctaveIndex - 1; ix >= 0; --ix) {
      if (ix < octaves && amplitudes_[static_cast<std::size_t>(ix)] != 0.0) {
        noiseLevels_[static_cast<std::size_t>(ix)].emplace(random);
      } else {
        random.consumeCount(262);
      }
    }
    if (zeroOctaveIndex < octaves - 1) {
      throw std::invalid_argument(
          "Positive octaves are disabled in legacy PerlinNoise");
    }
  }
  lowestFreqInputFactor_ = std::pow(2.0, -zeroOctaveIndex);
  lowestFreqValueFactor_ =
      std::pow(2.0, octaves - 1) / (std::pow(2.0, octaves) - 1.0);
  maxValue_ = edgeValue(2.0);

  octaveSlots_.reserve(noiseLevels_.size());
  double factor = lowestFreqInputFactor_;
  double valueFactor = lowestFreqValueFactor_;
  maxInputFactor_ = 0.0;
  for (std::size_t i = 0; i < noiseLevels_.size(); ++i) {
    if (noiseLevels_[i]) {
      octaveSlots_.push_back(OctaveSlot{&*noiseLevels_[i], factor,
                                        amplitudes_[i], valueFactor});
      if (factor > maxInputFactor_)
        maxInputFactor_ = factor;
    }
    factor *= 2.0;
    valueFactor /= 2.0;
  }
}

PerlinNoise PerlinNoise::create(RandomSource &random, int firstOctave,
                                std::vector<double> amplitudes) {
  return PerlinNoise(random, firstOctave, std::move(amplitudes), true);
}

PerlinNoise PerlinNoise::create(RandomSource &random,
                                std::span<const int> octaves) {
  auto [first, amps] = makeAmplitudesFromOctaveSet(octaves);
  return PerlinNoise(random, first, std::move(amps), true);
}

PerlinNoise PerlinNoise::createLegacyForBlendedNoise(
    RandomSource &random, std::span<const int> octaves) {
  auto [first, amps] = makeAmplitudesFromOctaveSet(octaves);
  return PerlinNoise(random, first, std::move(amps), false);
}

PerlinNoise PerlinNoise::createLegacyForNetherBiome(
    RandomSource &random, int firstOctave, std::vector<double> amplitudes) {
  return PerlinNoise(random, firstOctave, std::move(amplitudes), false);
}

double PerlinNoise::getValue(double x, double y, double z, double yScale,
                             double yFudge) const noexcept {
  double value = 0.0;
  const bool noWrap = (std::abs(x) * maxInputFactor_ < 16777216.0) &&
                      (std::abs(y) * maxInputFactor_ < 16777216.0) &&
                      (std::abs(z) * maxInputFactor_ < 16777216.0);
  if (yScale == 0.0) [[likely]] {
    if (noWrap) [[likely]] {
      for (const OctaveSlot &slot : octaveSlots_) {
        const double factor = slot.inputFactor;
        const double nv =
            slot.noise->noiseNoScale(x * factor, y * factor, z * factor);
        value += (slot.amplitude * nv) * slot.valueFactor;
      }
      return value;
    }
    for (const OctaveSlot &slot : octaveSlots_) {
      const double factor = slot.inputFactor;
      const double nv = slot.noise->noiseNoScale(
          wrap(x * factor), wrap(y * factor), wrap(z * factor));
      value += (slot.amplitude * nv) * slot.valueFactor;
    }
    return value;
  }
  if (noWrap) [[likely]] {
    for (const OctaveSlot &slot : octaveSlots_) {
      const double factor = slot.inputFactor;
      const double nv = slot.noise->noise(x * factor, y * factor, z * factor,
                                          yScale * factor, yFudge * factor);
      value += (slot.amplitude * nv) * slot.valueFactor;
    }
    return value;
  }
  for (const OctaveSlot &slot : octaveSlots_) {
    const double factor = slot.inputFactor;
    const double nv = slot.noise->noise(wrap(x * factor), wrap(y * factor),
                                        wrap(z * factor), yScale * factor,
                                        yFudge * factor);
    value += (slot.amplitude * nv) * slot.valueFactor;
  }
  return value;
}

double PerlinNoise::getValueXZ(double x, double z) const noexcept {
  double value = 0.0;
  if (std::abs(x) * maxInputFactor_ < 16777216.0 &&
      std::abs(z) * maxInputFactor_ < 16777216.0) [[likely]] {
    for (const OctaveSlot &slot : octaveSlots_) {
      const double factor = slot.inputFactor;
      const double nv = slot.noise->noiseXZ(x * factor, z * factor);
      value += (slot.amplitude * nv) * slot.valueFactor;
    }
    return value;
  }
  for (const OctaveSlot &slot : octaveSlots_) {
    const double factor = slot.inputFactor;
    const double nv = slot.noise->noiseXZ(wrap(x * factor), wrap(z * factor));
    value += (slot.amplitude * nv) * slot.valueFactor;
  }
  return value;
}

double PerlinNoise::getValueXY(double x, double y) const noexcept {
  double value = 0.0;
  if (std::abs(x) * maxInputFactor_ < 16777216.0 &&
      std::abs(y) * maxInputFactor_ < 16777216.0) [[likely]] {
    for (const OctaveSlot &slot : octaveSlots_) {
      const double factor = slot.inputFactor;
      const double nv = slot.noise->noiseXY(x * factor, y * factor);
      value += (slot.amplitude * nv) * slot.valueFactor;
    }
    return value;
  }
  for (const OctaveSlot &slot : octaveSlots_) {
    const double factor = slot.inputFactor;
    const double nv = slot.noise->noiseXY(wrap(x * factor), wrap(y * factor));
    value += (slot.amplitude * nv) * slot.valueFactor;
  }
  return value;
}

void PerlinNoise::getValueColumn(double x, const double *ys, std::size_t count,
                                 double z, double *out) const noexcept {
  std::fill_n(out, count, 0.0);
  double maxAbsY = 0.0;
  for (std::size_t j = 0; j < count; ++j)
    maxAbsY = std::max(maxAbsY, std::abs(ys[j]));
  const bool ysNoWrap = (maxAbsY * maxInputFactor_ < 16777216.0);
  for (const OctaveSlot &slot : octaveSlots_) {
    slot.noise->addNoiseColumn(x, ys, count, z, slot.inputFactor,
                               slot.amplitude, slot.valueFactor, out, ysNoWrap);
  }
}

double PerlinNoise::edgeValue(double noiseValue) const noexcept {
  double value = 0.0;
  double valueFactor = lowestFreqValueFactor_;
  for (std::size_t i = 0; i < noiseLevels_.size(); ++i) {
    if (noiseLevels_[i])
      value += amplitudes_[i] * noiseValue * valueFactor;
    valueFactor /= 2.0;
  }
  return value;
}

const ImprovedNoise *PerlinNoise::getOctaveNoise(int i) const noexcept {
  const int idx = static_cast<int>(noiseLevels_.size()) - 1 - i;
  if (idx < 0 || idx >= static_cast<int>(noiseLevels_.size()))
    return nullptr;
  return noiseLevels_[static_cast<std::size_t>(idx)]
             ? &*noiseLevels_[static_cast<std::size_t>(idx)]
             : nullptr;
}

NormalNoise::NormalNoise(RandomSource &random,
                         const NoiseParameters &parameters,
                         bool useNewInitialization)
    : first_(useNewInitialization
                 ? PerlinNoise::create(random, parameters.firstOctave,
                                       parameters.amplitudes)
                 : PerlinNoise::createLegacyForNetherBiome(
                       random, parameters.firstOctave, parameters.amplitudes)),
      second_(useNewInitialization
                  ? PerlinNoise::create(random, parameters.firstOctave,
                                        parameters.amplitudes)
                  : PerlinNoise::createLegacyForNetherBiome(
                        random, parameters.firstOctave, parameters.amplitudes)),
      parameters_(parameters) {
  int minOctave = std::numeric_limits<int>::max();
  int maxOctave = std::numeric_limits<int>::min();
  for (int i = 0; i < static_cast<int>(parameters.amplitudes.size()); ++i) {
    if (parameters.amplitudes[static_cast<std::size_t>(i)] != 0.0) {
      minOctave = std::min(minOctave, i);
      maxOctave = std::max(maxOctave, i);
    }
  }
  valueFactor_ =
      0.16666666666666666 / expectedDeviation(maxOctave - minOctave);
  maxValue_ = (first_.maxValue() + second_.maxValue()) * valueFactor_;
}

NormalNoise NormalNoise::create(RandomSource &random,
                                const NoiseParameters &parameters) {
  return NormalNoise(random, parameters, true);
}

NormalNoise
NormalNoise::createLegacyNetherBiome(RandomSource &random,
                                   const NoiseParameters &parameters) {
  return NormalNoise(random, parameters, false);
}

double NormalNoise::getValue(double x, double y, double z) const noexcept {
  const double x2 = x * kInputFactor;
  const double y2 = y * kInputFactor;
  const double z2 = z * kInputFactor;
  return (first_.getValue(x, y, z) + second_.getValue(x2, y2, z2)) *
         valueFactor_;
}

double NormalNoise::getValueXZ(double x, double z) const noexcept {
  const double x2 = x * kInputFactor;
  const double z2 = z * kInputFactor;
  return (first_.getValueXZ(x, z) + second_.getValueXZ(x2, z2)) * valueFactor_;
}

double NormalNoise::getValueXY(double x, double y) const noexcept {
  const double x2 = x * kInputFactor;
  const double y2 = y * kInputFactor;
  return (first_.getValueXY(x, y) + second_.getValueXY(x2, y2)) * valueFactor_;
}

void NormalNoise::getValueColumn(double x, const double *ys, std::size_t count,
                                 double z, double *out) const noexcept {
  if (count == 0)
    return;
  const double x2 = x * kInputFactor;
  const double z2 = z * kInputFactor;
  constexpr std::size_t kChunk = 64;
  double ys2[kChunk];
  double tmp[kChunk];
  for (std::size_t base = 0; base < count; base += kChunk) {
    const std::size_t n = std::min(kChunk, count - base);
    first_.getValueColumn(x, ys + base, n, z, out + base);
    for (std::size_t j = 0; j < n; ++j)
      ys2[j] = ys[base + j] * kInputFactor;
    second_.getValueColumn(x2, ys2, n, z2, tmp);
    for (std::size_t j = 0; j < n; ++j)
      out[base + j] = (out[base + j] + tmp[j]) * valueFactor_;
  }
}

namespace {

PerlinNoise buildBlendedOctaves(RandomSource &random, int minOctave,
                                int maxOctave) {
  std::vector<int> octaves;
  octaves.reserve(static_cast<std::size_t>(maxOctave - minOctave + 1));
  for (int o = minOctave; o <= maxOctave; ++o)
    octaves.push_back(o);
  return PerlinNoise::createLegacyForBlendedNoise(random, octaves);
}

} // namespace

BlendedNoise::BlendedNoise(RandomSource &random, double xzScale, double yScale,
                           double xzFactor, double yFactor,
                           double smearScaleMultiplier)
    : minLimitNoise_(buildBlendedOctaves(random, -15, 0)),
      maxLimitNoise_(buildBlendedOctaves(random, -15, 0)),
      mainNoise_(buildBlendedOctaves(random, -7, 0)),
      xzMultiplier_(684.412 * xzScale), yMultiplier_(684.412 * yScale),
      xzFactor_(xzFactor), yFactor_(yFactor),
      smearScaleMultiplier_(smearScaleMultiplier),
      maxValue_(minLimitNoise_.maxBrokenValue(yMultiplier_)),
      xzScale_(xzScale), yScale_(yScale) {}

BlendedNoise BlendedNoise::createUnseeded(double xzScale, double yScale,
                                          double xzFactor, double yFactor,
                                          double smearScaleMultiplier) {
  XoroshiroRandomSource zero(0LL);
  return BlendedNoise(zero, xzScale, yScale, xzFactor, yFactor,
                      smearScaleMultiplier);
}

BlendedNoise BlendedNoise::withNewRandom(RandomSource &terrainRandom) const {
  return BlendedNoise(terrainRandom, xzScale_, yScale_, xzFactor_, yFactor_,
                      smearScaleMultiplier_);
}

double BlendedNoise::compute(int blockX, int blockY, int blockZ) const noexcept {
  const double limitX = static_cast<double>(blockX) * xzMultiplier_;
  const double limitY = static_cast<double>(blockY) * yMultiplier_;
  const double limitZ = static_cast<double>(blockZ) * xzMultiplier_;
  const double mainX = limitX / xzFactor_;
  const double mainY = limitY / yFactor_;
  const double mainZ = limitZ / xzFactor_;
  const double limitSmear = yMultiplier_ * smearScaleMultiplier_;
  const double mainSmear = limitSmear / yFactor_;

  double mainNoiseValue = 0.0;
  double pow = 1.0;
  for (int i = 0; i < 8; ++i) {
    if (const ImprovedNoise *n = mainNoise_.getOctaveNoise(i)) {
      mainNoiseValue +=
          n->noise(PerlinNoise::wrap(mainX * pow),
                   PerlinNoise::wrap(mainY * pow),
                   PerlinNoise::wrap(mainZ * pow), mainSmear * pow,
                   mainY * pow) /
          pow;
    }
    pow /= 2.0;
  }

  const double factor = (mainNoiseValue / 10.0 + 1.0) / 2.0;
  const bool isMax = factor >= 1.0;
  const bool isMin = factor <= 0.0;
  double blendMin = 0.0;
  double blendMax = 0.0;
  pow = 1.0;
  for (int i = 0; i < 16; ++i) {
    const double wx = PerlinNoise::wrap(limitX * pow);
    const double wy = PerlinNoise::wrap(limitY * pow);
    const double wz = PerlinNoise::wrap(limitZ * pow);
    const double yScalePow = limitSmear * pow;
    if (!isMax) {
      if (const ImprovedNoise *mn = minLimitNoise_.getOctaveNoise(i))
        blendMin += mn->noise(wx, wy, wz, yScalePow, limitY * pow) / pow;
    }
    if (!isMin) {
      if (const ImprovedNoise *mx = maxLimitNoise_.getOctaveNoise(i))
        blendMax += mx->noise(wx, wy, wz, yScalePow, limitY * pow) / pow;
    }
    pow /= 2.0;
  }
  return worldgen_math::clampedLerp(factor, blendMin / 512.0, blendMax / 512.0) /
         128.0;
}

void BlendedNoise::computeColumn(int blockX, int baseY, int stepY,
                                 std::size_t count, int blockZ,
                                 double *out) const noexcept {
  if (count == 0)
    return;
  const double limitX = static_cast<double>(blockX) * xzMultiplier_;
  const double limitZ = static_cast<double>(blockZ) * xzMultiplier_;
  const double mainX = limitX / xzFactor_;
  const double mainZ = limitZ / xzFactor_;
  const double limitSmear = yMultiplier_ * smearScaleMultiplier_;
  const double mainSmear = limitSmear / yFactor_;

  constexpr std::size_t kChunk = 64;
  double limitYs[kChunk];
  double mainYs[kChunk];
  double mainVals[kChunk];
  double factors[kChunk];
  double minYs[kChunk];
  double maxYs[kChunk];
  double minVals[kChunk];
  double maxVals[kChunk];
  std::uint8_t minIdx[kChunk];
  std::uint8_t maxIdx[kChunk];
  double blendMinFull[kChunk];
  double blendMaxFull[kChunk];

  for (std::size_t base = 0; base < count; base += kChunk) {
    const std::size_t n = std::min(kChunk, count - base);
    for (std::size_t j = 0; j < n; ++j) {
      const int by = baseY + static_cast<int>(base + j) * stepY;
      const double ly = static_cast<double>(by) * yMultiplier_;
      limitYs[j] = ly;
      mainYs[j] = ly / yFactor_;
      mainVals[j] = 0.0;
    }

    const bool mainYsNoWrap =
        (std::abs(mainYs[0]) < 16777216.0 &&
         std::abs(mainYs[n - 1]) < 16777216.0);
    const bool limitYsNoWrap =
        (std::abs(limitYs[0]) < 16777216.0 &&
         std::abs(limitYs[n - 1]) < 16777216.0);

    double pow = 1.0;
    double invPow = 1.0;
    for (int i = 0; i < 8; ++i) {
      if (const ImprovedNoise *oct = mainNoise_.getOctaveNoise(i)) {
        oct->addNoiseColumnSmeared(mainX, mainYs, n, mainZ, pow,
                                   mainSmear * pow, invPow, mainVals,
                                   mainYsNoWrap);
      }
      pow *= 0.5;
      invPow *= 2.0;
    }

    std::size_t nMin = 0;
    std::size_t nMax = 0;
    for (std::size_t j = 0; j < n; ++j) {
      const double f = (mainVals[j] / 10.0 + 1.0) / 2.0;
      factors[j] = f;
      blendMinFull[j] = 0.0;
      blendMaxFull[j] = 0.0;
      if (f < 1.0) {
        minYs[nMin] = limitYs[j];
        minIdx[nMin] = static_cast<std::uint8_t>(j);
        minVals[nMin] = 0.0;
        ++nMin;
      }
      if (f > 0.0) {
        maxYs[nMax] = limitYs[j];
        maxIdx[nMax] = static_cast<std::uint8_t>(j);
        maxVals[nMax] = 0.0;
        ++nMax;
      }
    }

    if (nMin > 0 || nMax > 0) {
      pow = 1.0;
      invPow = 1.0;
      for (int i = 0; i < 16; ++i) {
        const double yScalePow = limitSmear * pow;
        if (nMin > 0) {
          if (const ImprovedNoise *mn = minLimitNoise_.getOctaveNoise(i)) {
            mn->addNoiseColumnSmeared(limitX, minYs, nMin, limitZ, pow,
                                      yScalePow, invPow, minVals,
                                      limitYsNoWrap);
          }
        }
        if (nMax > 0) {
          if (const ImprovedNoise *mx = maxLimitNoise_.getOctaveNoise(i)) {
            mx->addNoiseColumnSmeared(limitX, maxYs, nMax, limitZ, pow,
                                      yScalePow, invPow, maxVals,
                                      limitYsNoWrap);
          }
        }
        pow *= 0.5;
        invPow *= 2.0;
      }
      for (std::size_t k = 0; k < nMin; ++k)
        blendMinFull[minIdx[k]] = minVals[k];
      for (std::size_t k = 0; k < nMax; ++k)
        blendMaxFull[maxIdx[k]] = maxVals[k];
    }

    for (std::size_t j = 0; j < n; ++j) {
      out[base + j] =
          worldgen_math::clampedLerp(factors[j], blendMinFull[j] / 512.0,
                                     blendMaxFull[j] / 512.0) /
          128.0;
    }
  }
}

} // namespace tuff::worldgen
