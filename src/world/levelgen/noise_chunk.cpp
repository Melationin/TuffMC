#include "tuff/world/levelgen/noise_chunk.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <stdexcept>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace tuff::worldgen {
namespace {

int floorDiv(int a, int b) noexcept {
  const int q = a / b;
  const int r = a % b;
  return (r != 0 && ((a ^ b) < 0)) ? q - 1 : q;
}

int floorMod(int a, int b) noexcept {
  const int r = a % b;
  return (r < 0) ? r + b : r;
}

std::int64_t packColumn(int x, int z) noexcept {
  return (static_cast<std::int64_t>(x) & 0xFFFFFFFFLL) |
         ((static_cast<std::int64_t>(z) & 0xFFFFFFFFLL) << 32);
}

struct BlendAlphaState final : CustomDensityFunction {
  explicit BlendAlphaState(std::shared_ptr<const Blender> b)
      : blender(std::move(b)) {}

  double compute(const DensityFunctionContext &ctx) override {
    return blender->blendOffsetAndFactor(ctx.blockX, ctx.blockZ).alpha;
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    int bx = 0, bz = 0, baseY = 0, stepY = 0;
    if (provider.sliceColumnParams(bx, bz, baseY, stepY)) {
      std::fill_n(output, count, blender->blendOffsetAndFactor(bx, bz).alpha);
      return;
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto c = provider.forIndex(static_cast<int>(i));
      output[i] = blender->blendOffsetAndFactor(c.blockX, c.blockZ).alpha;
    }
  }

  bool isYIndependent() const noexcept override { return true; }

  std::shared_ptr<const Blender> blender;
};

struct BlendOffsetState final : CustomDensityFunction {
  explicit BlendOffsetState(std::shared_ptr<const Blender> b)
      : blender(std::move(b)) {}

  double compute(const DensityFunctionContext &ctx) override {
    return blender->blendOffsetAndFactor(ctx.blockX, ctx.blockZ).blendingOffset;
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    int bx = 0, bz = 0, baseY = 0, stepY = 0;
    if (provider.sliceColumnParams(bx, bz, baseY, stepY)) {
      std::fill_n(output, count,
                  blender->blendOffsetAndFactor(bx, bz).blendingOffset);
      return;
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto c = provider.forIndex(static_cast<int>(i));
      output[i] =
          blender->blendOffsetAndFactor(c.blockX, c.blockZ).blendingOffset;
    }
  }

  bool isYIndependent() const noexcept override { return true; }

  std::shared_ptr<const Blender> blender;
};

struct BlendDensityState final : CustomDensityFunction {
  BlendDensityState(DensityNodePtr in, std::shared_ptr<const Blender> b)
      : input(std::move(in)), blender(std::move(b)) {}

  double compute(const DensityFunctionContext &ctx) override {
    const double val = input ? input->compute(ctx) : 0.0;
    return blender->blendDensity(ctx, val);
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    if (input)
      input->fillArray(output, count, provider);
    else
      std::fill_n(output, count, 0.0);
    for (std::size_t i = 0; i < count; ++i) {
      const auto c = provider.forIndex(static_cast<int>(i));
      output[i] = blender->blendDensity(c, output[i]);
    }
  }

  bool isYIndependent() const noexcept override { return false; }

  DensityNodePtr input;
  std::shared_ptr<const Blender> blender;
};

} // namespace

struct NoiseChunk::Cache2DState final : CustomDensityFunction {
  explicit Cache2DState(DensityNodePtr fn)
      : function(std::move(fn)),
        yIndependent(!density_functions::dependsOnY(function.get())) {}

  double compute(const DensityFunctionContext &ctx) override {
    const std::int64_t key = packColumn(ctx.blockX, ctx.blockZ);
    if (count > 0 && keys[lastIdx] == key)
      return vals[lastIdx];
    for (std::uint8_t i = 0; i < count; ++i) {
      if (keys[i] == key) {
        lastIdx = i;
        return vals[i];
      }
    }
    const double v = function->compute(ctx);
    const std::uint8_t slot = count < 4 ? count++ : (nextEvict++ & 3u);
    keys[slot] = key;
    vals[slot] = v;
    lastIdx = slot;
    return v;
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    int bx = 0, bz = 0, baseY = 0, stepY = 0;
    if (yIndependent && count > 0 &&
        provider.sliceColumnParams(bx, bz, baseY, stepY)) {
      const double v = compute(provider.forIndex(0));
      std::fill_n(output, count, v);
      return;
    }
    function->fillArray(output, count, provider);
  }

  DensityNodePtr wrapped() const override { return function; }
  bool isYIndependent() const noexcept override { return yIndependent; }

  DensityNodePtr function;
  bool yIndependent = false;
  std::uint8_t count = 0;
  std::uint8_t lastIdx = 0;
  std::uint8_t nextEvict = 0;
  std::int64_t keys[4]{};
  double vals[4]{};
};

struct NoiseChunk::FlatCacheState final : CustomDensityFunction {
  FlatCacheState(DensityNodePtr fn, NoiseChunk &owner, bool fill)
      : function(std::move(fn)), owner_(owner), sizeXZ(owner.noiseSizeXZ_ + 1),
        values(static_cast<std::size_t>(sizeXZ * sizeXZ), 0.0) {
    if (fill) {
      for (int x = 0; x <= owner_.noiseSizeXZ_; ++x) {
        const int quartX = owner_.firstNoiseX_ + x;
        const int blockX = quartX * 4;
        for (int z = 0; z <= owner_.noiseSizeXZ_; ++z) {
          const int quartZ = owner_.firstNoiseZ_ + z;
          const int blockZ = quartZ * 4;
          values[static_cast<std::size_t>(x + z * sizeXZ)] = function->compute(
              DensityFunctionContext{blockX, 0, blockZ, nullptr, nullptr,
                                     owner_.activeBlender()});
        }
      }
    }
  }

  double compute(const DensityFunctionContext &ctx) override {
    const int quartX = ctx.blockX >> 2;
    const int quartZ = ctx.blockZ >> 2;
    const int x = quartX - owner_.firstNoiseX_;
    const int z = quartZ - owner_.firstNoiseZ_;
    if (x >= 0 && z >= 0 && x < sizeXZ && z < sizeXZ)
      return values[static_cast<std::size_t>(x + z * sizeXZ)];
    return function->compute(ctx);
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    int bx = 0, bz = 0, baseY = 0, stepY = 0;
    if (count > 0 && provider.sliceColumnParams(bx, bz, baseY, stepY)) {
      const double v = compute(provider.forIndex(0));
      std::fill_n(output, count, v);
      return;
    }
    provider.fillAllDirectly(output, count, *ownerNode);
  }

  DensityNodePtr wrapped() const override { return function; }
  bool isYIndependent() const noexcept override { return true; }

  DensityNodePtr function;
  NoiseChunk &owner_;
  int sizeXZ = 1;
  std::vector<double> values;
  const DensityNode *ownerNode = nullptr;
};

struct NoiseChunk::CacheAllInCellState final : CustomDensityFunction {
  CacheAllInCellState(DensityNodePtr fn, NoiseChunk &owner)
      : noiseFiller(std::move(fn)), owner_(owner),
        values(static_cast<std::size_t>(owner.cellWidth_ * owner.cellWidth_ *
                                        owner.cellHeight_),
               0.0) {}

  double compute(const DensityFunctionContext &ctx) override {
    if (ctx.activeToken != &owner_) [[unlikely]]
      return noiseFiller->compute(ctx);
    assert(owner_.interpolating_);
    const int x = owner_.inCellX_;
    const int y = owner_.inCellY_;
    const int z = owner_.inCellZ_;
    if (static_cast<unsigned>(x) < static_cast<unsigned>(owner_.cellWidth_) &&
        static_cast<unsigned>(y) < static_cast<unsigned>(owner_.cellHeight_) &&
        static_cast<unsigned>(z) < static_cast<unsigned>(owner_.cellWidth_))
        [[likely]] {
      const std::size_t idx = static_cast<std::size_t>(
          ((owner_.cellHeight_ - 1 - y) * owner_.cellWidth_ + x) *
              owner_.cellWidth_ +
          z);
      return values[idx];
    }
    return noiseFiller->compute(ctx);
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    provider.fillAllDirectly(output, count, *ownerNode);
  }

  DensityNodePtr wrapped() const override { return noiseFiller; }

  DensityNodePtr noiseFiller;
  NoiseChunk &owner_;
  std::vector<double> values;
  const DensityNode *ownerNode = nullptr;
};

struct NoiseChunk::CacheOnceState final : CustomDensityFunction {
  CacheOnceState(DensityNodePtr fn, NoiseChunk &owner)
      : function(std::move(fn)), owner_(owner),
        yIndependent(!density_functions::dependsOnY(function.get())) {}

  double compute(const DensityFunctionContext &ctx) override {
    if (ctx.activeToken != &owner_)
      return function->compute(ctx);
    if (hasArray && lastArrayCounter == owner_.arrayInterpolationCounter_ &&
        owner_.arrayIndex_ >= lastArrayOffset &&
        owner_.arrayIndex_ < lastArrayOffset + lastArray.size())
      return lastArray[owner_.arrayIndex_ - lastArrayOffset];
    if (hasValue && lastCounter == owner_.interpolationCounter_)
      return lastValue;
    hasValue = true;
    lastCounter = owner_.interpolationCounter_;
    lastValue = function->compute(ctx);
    return lastValue;
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    const std::size_t off = provider.sliceOffset();
    if (hasArray && lastArrayCounter == owner_.arrayInterpolationCounter_ &&
        off >= lastArrayOffset &&
        off + count <= lastArrayOffset + lastArray.size()) {
      std::copy_n(lastArray.data() + (off - lastArrayOffset), count, output);
      return;
    }
    function->fillArray(output, count, provider);
    if (!hasArray || lastArrayCounter != owner_.arrayInterpolationCounter_ ||
        count > lastArray.size()) {
      lastArray.assign(output, output + count);
      lastArrayOffset = off;
      hasArray = true;
      lastArrayCounter = owner_.arrayInterpolationCounter_;
    }
  }

  DensityNodePtr wrapped() const override { return function; }
  bool isYIndependent() const noexcept override { return yIndependent; }

  DensityNodePtr function;
  NoiseChunk &owner_;
  bool yIndependent = false;
  bool hasValue = false;
  bool hasArray = false;
  std::uint64_t lastCounter = 0;
  std::uint64_t lastArrayCounter = 0;
  std::size_t lastArrayOffset = 0;
  double lastValue = 0.0;
  std::vector<double> lastArray;
};

struct NoiseChunk::NoiseInterpolatorState final : CustomDensityFunction {
  NoiseInterpolatorState(DensityNodePtr fn, NoiseChunk &owner)
      : noiseFiller(std::move(fn)), owner_(owner),
        strideY(static_cast<std::size_t>(owner.cellCountY_ + 1)) {
    if (!owner_.isColumn_) {
      const std::size_t total =
          static_cast<std::size_t>(owner_.cellCountXZ_ + 1) * strideY;
      slice0.assign(total, 0.0);
      slice1.assign(total, 0.0);
    }
  }

  void ensureSlicesAllocated() {
    if (slice0.empty()) {
      const std::size_t total =
          static_cast<std::size_t>(owner_.cellCountXZ_ + 1) * strideY;
      slice0.assign(total, 0.0);
      slice1.assign(total, 0.0);
    }
  }

  void selectCellYZ(int cellYIndex, int cellZIndex) noexcept {
    const std::size_t off00 =
        static_cast<std::size_t>(cellZIndex) * strideY +
        static_cast<std::size_t>(cellYIndex);
    const std::size_t off10 = off00 + strideY;
    noise000 = slice0[off00];
    noise010 = slice0[off00 + 1];
    noise001 = slice0[off10];
    noise011 = slice0[off10 + 1];
    noise100 = slice1[off00];
    noise110 = slice1[off00 + 1];
    noise101 = slice1[off10];
    noise111 = slice1[off10 + 1];
  }

  bool allEightCornersNonPositive(int cellYIndex,
                                  int cellZIndex) const noexcept {
    const std::size_t off00 =
        static_cast<std::size_t>(cellZIndex) * strideY +
        static_cast<std::size_t>(cellYIndex);
    const std::size_t off10 = off00 + strideY;
    const double c0 = slice0[off00];
    const double c1 = slice0[off00 + 1];
    const double c2 = slice0[off10];
    const double c3 = slice0[off10 + 1];
    const double c4 = slice1[off00];
    const double c5 = slice1[off00 + 1];
    const double c6 = slice1[off10];
    const double c7 = slice1[off10 + 1];
    return std::isfinite(c0) && c0 <= 0.0 && std::isfinite(c1) && c1 <= 0.0 &&
           std::isfinite(c2) && c2 <= 0.0 && std::isfinite(c3) && c3 <= 0.0 &&
           std::isfinite(c4) && c4 <= 0.0 && std::isfinite(c5) && c5 <= 0.0 &&
           std::isfinite(c6) && c6 <= 0.0 && std::isfinite(c7) && c7 <= 0.0;
  }

  void updateForY(double factorY) noexcept {
    valueXZ00 = worldgen_math::lerp(factorY, noise000, noise010);
    valueXZ10 = worldgen_math::lerp(factorY, noise100, noise110);
    valueXZ01 = worldgen_math::lerp(factorY, noise001, noise011);
    valueXZ11 = worldgen_math::lerp(factorY, noise101, noise111);
  }

  void updateForX(double factorX) noexcept {
    valueZ0 = worldgen_math::lerp(factorX, valueXZ00, valueXZ10);
    valueZ1 = worldgen_math::lerp(factorX, valueXZ01, valueXZ11);
  }

  void updateForZ(double factorZ) noexcept {
    value = worldgen_math::lerp(factorZ, valueZ0, valueZ1);
  }

  void swapSlices() noexcept { slice0.swap(slice1); }

  double compute(const DensityFunctionContext &ctx) override {
    if (ctx.activeToken != &owner_) [[unlikely]]
      return noiseFiller->compute(ctx);
    assert(owner_.interpolating_);
    if (!owner_.fillingCell_) [[likely]]
      return value;
    return worldgen_math::lerp3(
        static_cast<double>(owner_.inCellX_) /
            static_cast<double>(owner_.cellWidth_),
        static_cast<double>(owner_.inCellY_) /
            static_cast<double>(owner_.cellHeight_),
        static_cast<double>(owner_.inCellZ_) /
            static_cast<double>(owner_.cellWidth_),
        noise000, noise100, noise010, noise110, noise001, noise101, noise011,
        noise111);
  }

  void fillArray(double *output, std::size_t count,
                 DensityContextProvider &provider) override {
    if (owner_.fillingCell_) {
      const int cw = owner_.cellWidth_;
      const int ch = owner_.cellHeight_;
      if (provider.noiseChunkToken() == &owner_ &&
          count == static_cast<std::size_t>(cw * cw * ch) && cw <= 16) {
        const double invH = 1.0 / static_cast<double>(ch);
        if (cw == 4) [[likely]] {
          double y00[4], y01[4], y10[4], y11[4];
          const double d00 = noise100 - noise000;
          const double d01 = noise110 - noise010;
          const double d10 = noise101 - noise001;
          const double d11 = noise111 - noise011;
          y00[0] = noise000;
          y01[0] = noise010;
          y10[0] = noise001;
          y11[0] = noise011;
          y00[1] = noise000 + 0.25 * d00;
          y01[1] = noise010 + 0.25 * d01;
          y10[1] = noise001 + 0.25 * d10;
          y11[1] = noise011 + 0.25 * d11;
          y00[2] = noise000 + 0.5 * d00;
          y01[2] = noise010 + 0.5 * d01;
          y10[2] = noise001 + 0.5 * d10;
          y11[2] = noise011 + 0.5 * d11;
          y00[3] = noise000 + 0.75 * d00;
          y01[3] = noise010 + 0.75 * d01;
          y10[3] = noise001 + 0.75 * d10;
          y11[3] = noise011 + 0.75 * d11;
#if defined(__SSE2__)
          const __m128d fz01 = _mm_set_pd(0.25, 0.0);
          const __m128d fz23 = _mm_set_pd(0.75, 0.5);
          double *dst = output;
          for (int y = ch - 1; y >= 0; --y) {
            const double fy = static_cast<double>(y) * invH;
            for (int x = 0; x < 4; ++x) {
              const double z0 = worldgen_math::lerp(fy, y00[x], y01[x]);
              const double z1 = worldgen_math::lerp(fy, y10[x], y11[x]);
              const __m128d vz0 = _mm_set1_pd(z0);
              const __m128d vdz = _mm_set1_pd(z1 - z0);
              _mm_storeu_pd(dst, _mm_add_pd(vz0, _mm_mul_pd(fz01, vdz)));
              _mm_storeu_pd(dst + 2, _mm_add_pd(vz0, _mm_mul_pd(fz23, vdz)));
              dst += 4;
            }
          }
#else
          std::size_t idx = 0;
          for (int y = ch - 1; y >= 0; --y) {
            const double fy = static_cast<double>(y) * invH;
            for (int x = 0; x < 4; ++x) {
              const double z0 = worldgen_math::lerp(fy, y00[x], y01[x]);
              const double z1 = worldgen_math::lerp(fy, y10[x], y11[x]);
              const double dz = z1 - z0;
              output[idx + 0] = z0 + 0.0 * dz;
              output[idx + 1] = z0 + 0.25 * dz;
              output[idx + 2] = z0 + 0.5 * dz;
              output[idx + 3] = z0 + 0.75 * dz;
              idx += 4;
            }
          }
#endif
          return;
        }
        const double invW = 1.0 / static_cast<double>(cw);
        double y00[16], y01[16], y10[16], y11[16], fz[16];
        for (int x = 0; x < cw; ++x) {
          const double fx = static_cast<double>(x) * invW;
          fz[x] = fx;
          y00[x] = worldgen_math::lerp(fx, noise000, noise100);
          y01[x] = worldgen_math::lerp(fx, noise010, noise110);
          y10[x] = worldgen_math::lerp(fx, noise001, noise101);
          y11[x] = worldgen_math::lerp(fx, noise011, noise111);
        }
        std::size_t idx = 0;
        for (int y = ch - 1; y >= 0; --y) {
          const double fy = static_cast<double>(y) * invH;
          for (int x = 0; x < cw; ++x) {
            const double z0 = worldgen_math::lerp(fy, y00[x], y01[x]);
            const double z1 = worldgen_math::lerp(fy, y10[x], y11[x]);
            for (int z = 0; z < cw; ++z) {
              output[idx++] = worldgen_math::lerp(fz[z], z0, z1);
            }
          }
        }
        return;
      }
      provider.fillAllDirectly(output, count, *ownerNode);
    } else {
      noiseFiller->fillArray(output, count, provider);
    }
  }

  DensityNodePtr wrapped() const override { return noiseFiller; }

  bool cellValueBounds(double &outMin, double &outMax) const noexcept override {
    if (!owner_.fillingCell_)
      return false;
    const double c[8] = {noise000, noise001, noise100, noise101,
                         noise010, noise011, noise110, noise111};
    double lo = c[0];
    double hi = c[0];
    for (int i = 0; i < 8; ++i) {
      if (!std::isfinite(c[i]))
        return false;
      if (c[i] < lo)
        lo = c[i];
      if (c[i] > hi)
        hi = c[i];
    }
    outMin = lo;
    outMax = hi;
    return true;
  }

  DensityNodePtr noiseFiller;
  NoiseChunk &owner_;
  std::size_t strideY = 1;
  const DensityNode *ownerNode = nullptr;
  std::vector<double> slice0;
  std::vector<double> slice1;
  double noise000 = 0.0, noise001 = 0.0, noise100 = 0.0, noise101 = 0.0;
  double noise010 = 0.0, noise011 = 0.0, noise110 = 0.0, noise111 = 0.0;
  double valueXZ00 = 0.0, valueXZ10 = 0.0, valueXZ01 = 0.0, valueXZ11 = 0.0;
  double valueZ0 = 0.0, valueZ1 = 0.0, value = 0.0;
};

DensityFunctionContext NoiseChunk::SliceContextProvider::forIndex(int cellYIndex) {
  owner_.cellStartBlockY_ =
      (cellYIndex + owner_.cellNoiseMinY_) * owner_.cellHeight_;
  ++owner_.interpolationCounter_;
  owner_.inCellY_ = 0;
  owner_.arrayIndex_ = static_cast<std::size_t>(cellYIndex);
  return owner_.currentContext();
}

void NoiseChunk::SliceContextProvider::fillAllDirectly(double *output,
                                                       std::size_t count,
                                                       const DensityNode &node) {
  for (std::size_t i = 0; i < count; ++i) {
    output[i] = node.compute(forIndex(static_cast<int>(i)));
  }
}

bool NoiseChunk::SliceContextProvider::sliceColumnParams(
    int &blockX, int &blockZ, int &baseY, int &stepY) const noexcept {
  blockX = owner_.cellStartBlockX_ + owner_.inCellX_;
  blockZ = owner_.cellStartBlockZ_ + owner_.inCellZ_;
  baseY = owner_.cellNoiseMinY_ * owner_.cellHeight_;
  stepY = owner_.cellHeight_;
  return true;
}

std::unique_ptr<NoiseChunk>
NoiseChunk::forChunk(const BaseChunk &chunk, RandomState &randomState,
                     const NoiseGeneratorSettings &settings,
                     FluidPicker globalFluidPicker, DensityNodePtr beardifier,
                     std::shared_ptr<const Blender> blender) {
  const int newMinY = std::max(settings.minY, chunk.minY());
  const int rawTop = std::min(settings.minY + settings.height, chunk.maxY());
  const int clampedHeight = std::max(0, rawTop - newMinY);
  const int cw = settings.sizeHorizontal * 4;
  const int cellCountXZ = 16 / cw;
  return std::make_unique<NoiseChunk>(
      cellCountXZ, randomState, chunk.pos().x * 16, chunk.pos().z * 16,
      newMinY, clampedHeight, settings.sizeHorizontal, settings.sizeVertical,
      settings, std::move(globalFluidPicker), std::move(beardifier), true,
      false, std::move(blender));
}

std::unique_ptr<NoiseChunk>
NoiseChunk::forChunkBiomes(const BaseChunk &chunk, RandomState &randomState,
                           const NoiseGeneratorSettings &settings,
                           std::shared_ptr<const Blender> blender) {
  const int newMinY = std::max(settings.minY, chunk.minY());
  const int rawTop = std::min(settings.minY + settings.height, chunk.maxY());
  const int clampedHeight = std::max(0, rawTop - newMinY);
  const int cw = settings.sizeHorizontal * 4;
  const int cellCountXZ = 16 / cw;
  return std::make_unique<NoiseChunk>(
      cellCountXZ, randomState, chunk.pos().x * 16, chunk.pos().z * 16,
      newMinY, clampedHeight, settings.sizeHorizontal, settings.sizeVertical,
      settings, FluidPicker{}, DensityNodePtr{}, false, false,
      std::move(blender));
}

NoiseChunk::NoiseChunk(int cellCountXZ, RandomState &randomState,
                       int firstBlockX, int firstBlockZ, int minY, int height,
                       int sizeHorizontal, int sizeVertical,
                       const NoiseGeneratorSettings &settings,
                       FluidPicker globalFluidPicker, DensityNodePtr beardifier,
                       bool initTerrain, bool isColumn,
                       std::shared_ptr<const Blender> blender)
    : randomState_(&randomState), cellCountXZ_(cellCountXZ),
      cellWidth_(sizeHorizontal * 4), cellHeight_(sizeVertical * 4),
      minY_(minY), height_(height), isColumn_(isColumn),
      sliceFillingContextProvider_(*this),
      beardifier_(beardifier ? std::move(beardifier)
                             : density_functions::beardifier()),
      blender_((blender && !blender->isEmpty()) ? std::move(blender)
                                                : nullptr) {
  wrapped_.reserve(isColumn ? 64 : 256);
  interpolators_.reserve(16);
  cellCaches_.reserve(4);
  if (cellWidth_ == 4) {
    cellWidthShift_ = 2;
    cellWidthMask_ = 3;
  } else if (cellWidth_ == 8) {
    cellWidthShift_ = 3;
    cellWidthMask_ = 7;
  }
  cellCountY_ = floorDiv(height, cellHeight_);
  cellNoiseMinY_ = floorDiv(minY, cellHeight_);
  firstCellX_ = floorDiv(firstBlockX, cellWidth_);
  firstCellZ_ = floorDiv(firstBlockZ, cellWidth_);
  firstNoiseX_ = firstBlockX >> 2;
  firstNoiseZ_ = firstBlockZ >> 2;
  noiseSizeXZ_ = (cellCountXZ_ * cellWidth_) >> 2;

  if (initTerrain) {
    ensureTerrainInitialized(randomState, settings,
                             std::move(globalFluidPicker),
                             std::move(beardifier_), blender_);
  }
}

void NoiseChunk::ensureTerrainInitialized(RandomState &randomState,
                                          const NoiseGeneratorSettings &settings,
                                          FluidPicker globalFluidPicker,
                                          DensityNodePtr beardifier,
                                          std::shared_ptr<const Blender> blender) {
  if (terrainInitialized_)
    return;
  terrainInitialized_ = true;
  if (beardifier)
    beardifier_ = std::move(beardifier);
  if (!beardifier_)
    beardifier_ = density_functions::beardifier();
  if (blender && !blender->isEmpty() && blender_.get() != blender.get()) {
    blender_ = std::move(blender);
    blendAlphaNode_.reset();
    blendOffsetNode_.reset();
    wrapped_.clear();
  }

  const NoiseRouter &router = randomState.router();
  const int firstBlockX = firstCellX_ * cellWidth_;
  const int firstBlockZ = firstCellZ_ * cellWidth_;

  // 先包装核心地形通道与 preliminarySurfaceLevel
  DensityNodePtr wrappedFinal = wrap(router.finalDensity);
  preliminarySurfaceLevel_ = wrap(router.preliminarySurfaceLevel);
  const bool hasActiveBeardifier =
      beardifier_ && beardifier_->kind != DensityNodeKind::Beardifier;
  hasActiveBeardifier_ = hasActiveBeardifier;

  // 分析 wrappedFinal 的非正证明通道集合（对齐 SteelMC nonpositive.rs）：
  // 若所有证明插值器在当前单元 8 个角点均 <= 0（且有限），则 finalDensity 在单元内
  // 恒 <= 0，在高于含水层跳过高度且全局流体为空气时可直接跳过整单元插值与遍历。
  {
    struct ProofCond {
      bool strong = true;
      std::vector<std::size_t> channels;
    };
    auto mergeUnique = [](std::vector<std::size_t> a,
                          const std::vector<std::size_t> &b) {
      for (std::size_t v : b) {
        if (std::find(a.begin(), a.end(), v) == a.end())
          a.push_back(v);
      }
      std::sort(a.begin(), a.end());
      return a;
    };
    auto pickBetter = [](std::optional<ProofCond> a,
                         std::optional<ProofCond> b)
        -> std::optional<ProofCond> {
      if (!a)
        return b;
      if (!b)
        return a;
      if (a->channels.size() != b->channels.size())
        return a->channels.size() < b->channels.size() ? a : b;
      if (a->strong != b->strong)
        return a->strong ? a : b;
      return a;
    };
    auto analyze = [&](auto &self,
                       const DensityNode *node) -> std::optional<ProofCond> {
      if (!node)
        return std::nullopt;
      switch (node->kind) {
      case DensityNodeKind::Constant:
        if (std::isfinite(node->constantValue) && node->constantValue <= 0.0)
          return ProofCond{true, {}};
        return std::nullopt;
      case DensityNodeKind::Marker:
        return self(self, node->arg1.get());
      case DensityNodeKind::BlendDensity:
        return activeBlender() != nullptr ? std::nullopt
                                          : self(self, node->arg1.get());
      case DensityNodeKind::Clamp:
        if (std::isfinite(node->param1) && node->param1 <= 0.0)
          return self(self, node->arg1.get());
        return std::nullopt;
      case DensityNodeKind::Mapped:
        switch (node->mappedOp) {
        case MappedOp::Squeeze:
        case MappedOp::HalfNegative:
        case MappedOp::QuarterNegative:
        case MappedOp::Cube:
          return self(self, node->arg1.get());
        default:
          return std::nullopt;
        }
      case DensityNodeKind::TwoArg: {
        if (node->twoArgOp == TwoArgOp::Add) {
          auto a = self(self, node->arg1.get());
          auto b = self(self, node->arg2.get());
          if (!a || !b)
            return std::nullopt;
          return ProofCond{a->strong && b->strong,
                           mergeUnique(std::move(a->channels), b->channels)};
        }
        if (node->twoArgOp == TwoArgOp::Mul) {
          if (node->arg1 && node->arg1->kind == DensityNodeKind::Constant &&
              std::isfinite(node->arg1->constantValue) &&
              node->arg1->constantValue >= 0.0) {
            if (node->arg1->constantValue == 0.0)
              return ProofCond{true, {}};
            return self(self, node->arg2.get());
          }
          if (node->arg2 && node->arg2->kind == DensityNodeKind::Constant &&
              std::isfinite(node->arg2->constantValue) &&
              node->arg2->constantValue >= 0.0) {
            if (node->arg2->constantValue == 0.0)
              return ProofCond{true, {}};
            return self(self, node->arg1.get());
          }
          return std::nullopt;
        }
        if (node->twoArgOp == TwoArgOp::Min) {
          auto b = self(self, node->arg2.get());
          auto a = self(self, node->arg1.get());
          std::optional<ProofCond> fromB;
          if (b && b->strong)
            fromB = std::move(b);
          std::optional<ProofCond> fromA;
          if (a && a->strong) {
            a->strong = false;
            fromA = std::move(a);
          }
          return pickBetter(std::move(fromB), std::move(fromA));
        }
        return std::nullopt;
      }
      case DensityNodeKind::Custom: {
        if (!node->custom)
          return std::nullopt;
        for (std::size_t idx = 0; idx < interpolators_.size(); ++idx) {
          if (node->custom.get() == interpolators_[idx].get())
            return ProofCond{true, {idx}};
        }
        if (DensityNodePtr w = node->custom->wrapped())
          return self(self, w.get());
        return std::nullopt;
      }
      default:
        return std::nullopt;
      }
    };
    if (auto cond = analyze(analyze, wrappedFinal.get())) {
      hasNonPositiveProof_ = true;
      provingInterpIndices_ = std::move(cond->channels);
    } else {
      hasNonPositiveProof_ = false;
      provingInterpIndices_.clear();
    }
  }
  if (isColumn_) {
    fullNoiseDensity_ =
        hasActiveBeardifier
            ? density_functions::twoArg(TwoArgOp::Add, wrappedFinal,
                                        beardifier_)
            : wrappedFinal;
    finalCellCache_ = nullptr;
    postDensityInterpStart_ = 0;
  } else {
    DensityNodePtr finalExpr =
        hasActiveBeardifier
            ? density_functions::twoArg(TwoArgOp::Add, wrappedFinal,
                                        beardifier_)
            : wrappedFinal;
    DensityNodePtr baseFinal =
        density_functions::marker(MarkerKind::CacheAllInCell, finalExpr);
    fullNoiseDensity_ = wrap(baseFinal);
    finalCellCache_ = cellCaches_.empty() ? nullptr : cellCaches_.back().get();
    // 记录 finalDensity 自身使用的 interpolator 数量；之后若有含水层/矿脉新增插值器才需在体素循环中更新
    postDensityInterpStart_ = interpolators_.size();
  }

  NoiseRouter wrappedAquiferRouter{
      .barrierNoise = wrap(router.barrierNoise),
      .fluidLevelFloodednessNoise = wrap(router.fluidLevelFloodednessNoise),
      .fluidLevelSpreadNoise = wrap(router.fluidLevelSpreadNoise),
      .lavaNoise = wrap(router.lavaNoise),
      .temperature = {},
      .vegetation = {},
      .continents = {},
      .erosion = wrap(router.erosion),
      .depth = wrap(router.depth),
      .ridges = {},
      .preliminarySurfaceLevel = preliminarySurfaceLevel_,
      .finalDensity = wrappedFinal,
      .veinToggle = {},
      .veinRidged = {},
      .veinGap = {},
  };

  // 矿脉通道的 Interpolated 插值器只在 OreVeinifier 真正读取时推进；含水层/其它
  // postDensity 插值器在 [postDensityInterpStart_, eagerPostInterpEnd_) 内逐体素 eager 更新。
  eagerPostInterpEnd_ = interpolators_.size();
  veinInterpStart_ = eagerPostInterpEnd_;

  if (!settings.aquifersEnabled) {
    aquifer_ = Aquifer::createDisabled(std::move(globalFluidPicker));
  } else {
    const ChunkTicketPos cpos{firstBlockX >> 4, firstBlockZ >> 4};
    aquifer_ = Aquifer::create(*this, cpos, wrappedAquiferRouter,
                               randomState.aquiferRandom(), minY_, height_,
                               std::move(globalFluidPicker));
  }

  if (!isColumn_ && settings.oreVeinsEnabled) {
    DensityNodePtr wrappedVeinToggle = wrap(router.veinToggle);
    DensityNodePtr wrappedVeinRidged = wrap(router.veinRidged);
    DensityNodePtr wrappedVeinGap = wrap(router.veinGap);
    veinToggleInterp_ = nullptr;
    if (wrappedVeinToggle &&
        wrappedVeinToggle->kind == DensityNodeKind::Custom &&
        wrappedVeinToggle->custom) {
      for (const auto &interp : interpolators_) {
        if (wrappedVeinToggle->custom.get() == interp.get()) {
          veinToggleInterp_ = interp.get();
          break;
        }
      }
    }
    oreVeinifier_ = createOreVeinifier(
        wrappedVeinToggle, wrappedVeinRidged, wrappedVeinGap,
        randomState.oreRandom());
  }

  veinInterpEnd_ = interpolators_.size();
  hasPostDensityInterpolators_ = (eagerPostInterpEnd_ > postDensityInterpStart_);
}

DensityNodePtr NoiseChunk::wrap(const DensityNodePtr &function) {
  return wrapRec(function);
}

DensityNodePtr NoiseChunk::wrapRec(const DensityNodePtr &node) {
  if (!node)
    return nullptr;
  // DAG 无环：递归前不会重复访问同一节点，因此只需一个跨 wrap() 调用的 memo。
  if (auto it = wrapped_.find(node.get()); it != wrapped_.end())
    return it->second;

  auto rec = [&](const DensityNodePtr &child) { return wrapRec(child); };

  DensityNodePtr result;
  if (node->kind == DensityNodeKind::Marker) {
    const DensityNodePtr inner = rec(node->arg1);
    switch (node->markerKind) {
    case MarkerKind::Interpolated: {
      auto state = std::make_shared<NoiseInterpolatorState>(inner, *this);
      interpolators_.push_back(state);
      result = density_functions::custom(state, inner->minValue, inner->maxValue);
      state->ownerNode = result.get();
      break;
    }
    case MarkerKind::FlatCache: {
      auto state = std::make_shared<FlatCacheState>(inner, *this, true);
      result = density_functions::custom(state, inner->minValue, inner->maxValue);
      state->ownerNode = result.get();
      break;
    }
    case MarkerKind::Cache2D: {
      auto state = std::make_shared<Cache2DState>(inner);
      result = density_functions::custom(state, inner->minValue, inner->maxValue);
      break;
    }
    case MarkerKind::CacheOnce: {
      auto state = std::make_shared<CacheOnceState>(inner, *this);
      result = density_functions::custom(state, inner->minValue, inner->maxValue);
      break;
    }
    case MarkerKind::CacheAllInCell: {
      auto state = std::make_shared<CacheAllInCellState>(inner, *this);
      cellCaches_.push_back(state);
      result = density_functions::custom(state, inner->minValue, inner->maxValue);
      state->ownerNode = result.get();
      break;
    }
    }
  } else {
    switch (node->kind) {
    case DensityNodeKind::Constant:
    case DensityNodeKind::YClampedGradient:
    case DensityNodeKind::Noise:
    case DensityNodeKind::ShiftA:
    case DensityNodeKind::ShiftB:
    case DensityNodeKind::Shift:
    case DensityNodeKind::OldBlendedNoise:
    case DensityNodeKind::EndIslands:
    case DensityNodeKind::Custom:
      result = node;
      break;
    case DensityNodeKind::BlendAlpha:
      if (activeBlender() != nullptr) {
        if (!blendAlphaNode_) {
          blendAlphaNode_ = density_functions::custom(
              std::make_shared<BlendAlphaState>(blender_), 0.0, 1.0);
        }
        result = blendAlphaNode_;
      } else {
        result = node;
      }
      break;
    case DensityNodeKind::BlendOffset:
      if (activeBlender() != nullptr) {
        if (!blendOffsetNode_) {
          blendOffsetNode_ = density_functions::custom(
              std::make_shared<BlendOffsetState>(blender_), -1.0e9, 1.0e9);
        }
        result = blendOffsetNode_;
      } else {
        result = node;
      }
      break;
    case DensityNodeKind::Beardifier:
      result = beardifier_;
      break;
    case DensityNodeKind::Mapped: {
      DensityNodePtr c1 = rec(node->arg1);
      result = (c1.get() == node->arg1.get())
                   ? node
                   : density_functions::mapped(node->mappedOp, std::move(c1));
      break;
    }
    case DensityNodeKind::Clamp: {
      DensityNodePtr c1 = rec(node->arg1);
      result = (c1.get() == node->arg1.get())
                   ? node
                   : density_functions::clamp(std::move(c1), node->param1,
                                              node->param2);
      break;
    }
    case DensityNodeKind::TwoArg: {
      DensityNodePtr c1 = rec(node->arg1);
      DensityNodePtr c2 = rec(node->arg2);
      result = (c1.get() == node->arg1.get() && c2.get() == node->arg2.get())
                   ? node
                   : density_functions::twoArg(node->twoArgOp, std::move(c1),
                                               std::move(c2));
      break;
    }
    case DensityNodeKind::RangeChoice: {
      DensityNodePtr c1 = rec(node->arg1);
      DensityNodePtr c2 = rec(node->arg2);
      DensityNodePtr c3 = rec(node->arg3);
      result = (c1.get() == node->arg1.get() && c2.get() == node->arg2.get() &&
                c3.get() == node->arg3.get())
                   ? node
                   : density_functions::rangeChoice(
                         std::move(c1), node->param1, node->param2,
                         std::move(c2), std::move(c3));
      break;
    }
    case DensityNodeKind::ShiftedNoise: {
      DensityNodePtr c1 = rec(node->arg1);
      DensityNodePtr c2 = rec(node->arg2);
      DensityNodePtr c3 = rec(node->arg3);
      result = (c1.get() == node->arg1.get() && c2.get() == node->arg2.get() &&
                c3.get() == node->arg3.get())
                   ? node
                   : density_functions::shiftedNoise(
                         std::move(c1), std::move(c2), std::move(c3),
                         node->xzScale, node->yScale, node->noiseHolder.noiseId,
                         node->noiseHolder.noise);
      break;
    }
    case DensityNodeKind::WeirdScaledSampler: {
      DensityNodePtr c1 = rec(node->arg1);
      result = (c1.get() == node->arg1.get())
                   ? node
                   : density_functions::weirdScaledSampler(
                         std::move(c1), node->noiseHolder.noiseId,
                         node->rarityMapper, node->noiseHolder.noise);
      break;
    }
    case DensityNodeKind::Spline: {
      CubicSplinePtr sp = node->spline->mapAll(rec);
      result = (sp.get() == node->spline.get())
                   ? node
                   : density_functions::spline(std::move(sp));
      break;
    }
    case DensityNodeKind::FindTopSurface: {
      DensityNodePtr c1 = rec(node->arg1);
      DensityNodePtr c2 = rec(node->arg2);
      result = (c1.get() == node->arg1.get() && c2.get() == node->arg2.get())
                   ? node
                   : density_functions::findTopSurface(
                         std::move(c1), std::move(c2), node->intParam1,
                         node->intParam2);
      break;
    }
    case DensityNodeKind::BlendDensity: {
      DensityNodePtr c1 = rec(node->arg1);
      if (activeBlender() != nullptr) {
        result = density_functions::custom(
            std::make_shared<BlendDensityState>(std::move(c1), blender_),
            node->minValue, node->maxValue);
      } else {
        result = (c1.get() == node->arg1.get())
                     ? node
                     : density_functions::blendDensity(std::move(c1));
      }
      break;
    }
    case DensityNodeKind::Marker:
      break;
    }
  }

  wrapped_[node.get()] = result;
  return result;
}

ClimateSampler NoiseChunk::cachedClimateSampler(
    const NoiseRouter &router,
    std::vector<ClimateParameterPoint> spawnTarget) {
  ClimateSampler s{
      .temperature = wrap(router.temperature),
      .humidity = wrap(router.vegetation),
      .continentalness = wrap(router.continents),
      .erosion = wrap(router.erosion),
      .depth = wrap(router.depth),
      .weirdness = wrap(router.ridges),
      .spawnTarget = std::move(spawnTarget),
  };
  s.computeYDependentMask();
  return s;
}

int NoiseChunk::preliminarySurfaceLevel(int sampleX, int sampleZ) {
  const int quartX = sampleX >> 2;
  const int quartZ = sampleZ >> 2;
  const Blender *activeBlend = activeBlender();
  if (activeBlend == nullptr && randomState_ &&
      randomState_->isPreliminarySurfacePure()) {
    int cached = 0;
    if (randomState_->tryGetPreliminarySurface(quartX, quartZ, cached))
      return cached;
    const int quantizedX = quartX << 2;
    const int quantizedZ = quartZ << 2;
    const int val = static_cast<int>(std::floor(
        preliminarySurfaceLevel_
            ? preliminarySurfaceLevel_->compute(
                  DensityFunctionContext{quantizedX, 0, quantizedZ, nullptr})
            : 0.0));
    randomState_->putPreliminarySurface(quartX, quartZ, val);
    return val;
  }
  const int quantizedX = quartX << 2;
  const int quantizedZ = quartZ << 2;
  const std::int64_t key = packColumn(quantizedX, quantizedZ);
  const auto &pred = preliminarySurfaceLevelCache_.find(key);
  if (pred != preliminarySurfaceLevelCache_.end()) {
    return pred->second;
  }
  const int val = static_cast<int>(std::floor(
      preliminarySurfaceLevel_
          ? preliminarySurfaceLevel_->compute(DensityFunctionContext{
                quantizedX, 0, quantizedZ, nullptr, nullptr, activeBlend})
          : 0.0));
  preliminarySurfaceLevelCache_[key] = val;
  return val;
}

int NoiseChunk::maxPreliminarySurfaceLevel(int minBlockX, int minBlockZ,
                                           int maxBlockX, int maxBlockZ) {
  int maxY = std::numeric_limits<int>::min();
  for (int blockZ = minBlockZ; blockZ <= maxBlockZ; blockZ += 4) {
    for (int blockX = minBlockX; blockX <= maxBlockX; blockX += 4) {
      maxY = std::max(maxY, preliminarySurfaceLevel(blockX, blockZ));
    }
  }
  return maxY;
}

DensityFunctionContext NoiseChunk::forIndex(int cellIndex) {
  int zInCell = 0;
  int xInCell = 0;
  int yInCell = 0;
  if (cellWidthShift_ >= 0) {
    zInCell = cellIndex & cellWidthMask_;
    const int xyIndex = cellIndex >> cellWidthShift_;
    xInCell = xyIndex & cellWidthMask_;
    yInCell = cellHeight_ - 1 - (xyIndex >> cellWidthShift_);
  } else {
    zInCell = floorMod(cellIndex, cellWidth_);
    const int xyIndex = floorDiv(cellIndex, cellWidth_);
    xInCell = floorMod(xyIndex, cellWidth_);
    yInCell = cellHeight_ - 1 - floorDiv(xyIndex, cellWidth_);
  }
  inCellX_ = xInCell;
  inCellY_ = yInCell;
  inCellZ_ = zInCell;
  arrayIndex_ = static_cast<std::size_t>(cellIndex);
  return currentContext();
}

void NoiseChunk::fillAllDirectly(double *output, std::size_t,
                                 const DensityNode &node) {
  arrayIndex_ = 0;
  for (int yInCell = cellHeight_ - 1; yInCell >= 0; --yInCell) {
    inCellY_ = yInCell;
    for (int xInCell = 0; xInCell < cellWidth_; ++xInCell) {
      inCellX_ = xInCell;
      for (int zInCell = 0; zInCell < cellWidth_; ++zInCell) {
        inCellZ_ = zInCell;
        output[arrayIndex_++] = node.compute(currentContext());
      }
    }
  }
}

void NoiseChunk::fillSlice(bool slice0, int cellX) {
  cellStartBlockX_ = cellX * cellWidth_;
  inCellX_ = 0;
  const std::size_t sliceLen = static_cast<std::size_t>(cellCountY_ + 1);
  const std::size_t nInterp = interpolators_.size();
  const bool canShareCorners =
      !isColumn_ && activeBlender() == nullptr && randomState_ &&
      randomState_->areInterpolatedSubtreesPure() && nInterp > 0 &&
      cellWidth_ * cellCountXZ_ == 16;
  const bool sharedX = canShareCorners && ((cellX % cellCountXZ_) == 0);
  const std::size_t packedLen = nInterp * sliceLen;
  double packStack[512];
  std::vector<double> packHeap;
  double *packBuf = packStack;
  if (canShareCorners && packedLen > 512) {
    packHeap.resize(packedLen);
    packBuf = packHeap.data();
  }

  for (int cellZIndex = 0; cellZIndex <= cellCountXZ_; ++cellZIndex) {
    const int cellZ = firstCellZ_ + cellZIndex;
    cellStartBlockZ_ = cellZ * cellWidth_;
    inCellZ_ = 0;
    const bool sharedZ = canShareCorners && ((cellZ % cellCountXZ_) == 0);
    const std::uint8_t users =
        canShareCorners
            ? static_cast<std::uint8_t>((sharedX ? 2u : 1u) *
                                        (sharedZ ? 2u : 1u))
            : static_cast<std::uint8_t>(1u);
    if (users > 1) {
      const RandomState::CornerColumnKey key{
          .cellX = static_cast<std::int32_t>(cellX),
          .cellZ = static_cast<std::int32_t>(cellZ),
          .cellNoiseMinY = static_cast<std::int16_t>(cellNoiseMinY_),
          .cellCountY = static_cast<std::uint16_t>(cellCountY_),
          .cellWidth = static_cast<std::uint16_t>(cellWidth_),
          .cellHeight = static_cast<std::uint16_t>(cellHeight_),
          .interpCount = static_cast<std::uint16_t>(nInterp),
      };
      if (randomState_->tryConsumeCornerColumn(key, {packBuf, packedLen})) {
        for (std::size_t k = 0; k < nInterp; ++k) {
          const auto &interp = interpolators_[k];
          interp->ensureSlicesAllocated();
          double *dst =
              (slice0 ? interp->slice0 : interp->slice1).data() +
              static_cast<std::size_t>(cellZIndex) * interp->strideY;
          std::copy_n(packBuf + k * sliceLen, sliceLen, dst);
        }
        continue;
      }
      ++arrayInterpolationCounter_;
      for (std::size_t k = 0; k < nInterp; ++k) {
        const auto &interp = interpolators_[k];
        interp->ensureSlicesAllocated();
        double *dst =
            (slice0 ? interp->slice0 : interp->slice1).data() +
            static_cast<std::size_t>(cellZIndex) * interp->strideY;
        interp->noiseFiller->fillArray(dst, sliceLen,
                                       sliceFillingContextProvider_);
        std::copy_n(dst, sliceLen, packBuf + k * sliceLen);
      }
      randomState_->produceCornerColumn(key, users, {packBuf, packedLen});
      continue;
    }

    ++arrayInterpolationCounter_;
    for (const auto &interp : interpolators_) {
      interp->ensureSlicesAllocated();
      double *dst =
          (slice0 ? interp->slice0 : interp->slice1).data() +
          static_cast<std::size_t>(cellZIndex) * interp->strideY;
      interp->noiseFiller->fillArray(dst, sliceLen, sliceFillingContextProvider_);
    }
  }
  ++arrayInterpolationCounter_;
}

void NoiseChunk::initializeForFirstCellX() {
  if (interpolating_)
    throw std::runtime_error("Starting NoiseChunk interpolation twice");
  interpolating_ = true;
  interpolationCounter_ = 0;
  fillSlice(true, firstCellX_);
}

void NoiseChunk::advanceCellX(int cellXIndex) {
  fillSlice(false, firstCellX_ + cellXIndex + 1);
  cellStartBlockX_ = (firstCellX_ + cellXIndex) * cellWidth_;
}

void NoiseChunk::selectCellYZ(int cellYIndex, int cellZIndex) {
  for (const auto &interp : interpolators_)
    interp->selectCellYZ(cellYIndex, cellZIndex);

  fillingCell_ = true;
  cellStartBlockY_ = (cellYIndex + cellNoiseMinY_) * cellHeight_;
  cellStartBlockZ_ = (firstCellZ_ + cellZIndex) * cellWidth_;
  if (!oreVeinifier_) {
    cellHasOreVein_ = false;
  } else {
    const int topY = cellStartBlockY_ + cellHeight_ - 1;
    if (topY < -60 || cellStartBlockY_ > 50 ||
        (cellStartBlockY_ > -8 && topY < 0)) {
      cellHasOreVein_ = false;
    } else if (veinToggleInterp_ != nullptr) {
      double lo = 0.0, hi = 0.0;
      if (veinToggleInterp_->cellValueBounds(lo, hi) && lo > -0.399999 &&
          hi < 0.399999) {
        cellHasOreVein_ = false;
      } else {
        cellHasOreVein_ = true;
      }
    } else {
      cellHasOreVein_ = true;
    }
  }
  ++arrayInterpolationCounter_;

  for (const auto &cellCache : cellCaches_) {
    cellCache->noiseFiller->fillArray(cellCache->values.data(),
                                      cellCache->values.size(), *this);
  }

  ++arrayInterpolationCounter_;
  fillingCell_ = false;
}

void NoiseChunk::updateForY(int posY, double factorY) {
  inCellY_ = posY - cellStartBlockY_;
  for (std::size_t i = postDensityInterpStart_; i < eagerPostInterpEnd_; ++i)
    interpolators_[i]->updateForY(factorY);
}

void NoiseChunk::updateForX(int posX, double factorX) {
  inCellX_ = posX - cellStartBlockX_;
  for (std::size_t i = postDensityInterpStart_; i < eagerPostInterpEnd_; ++i)
    interpolators_[i]->updateForX(factorX);
}

void NoiseChunk::updateForZ(int posZ, double factorZ) {
  inCellZ_ = posZ - cellStartBlockZ_;
  ++interpolationCounter_;
  for (std::size_t i = postDensityInterpStart_; i < eagerPostInterpEnd_; ++i)
    interpolators_[i]->updateForZ(factorZ);
}

void NoiseChunk::swapSlices() {
  for (const auto &interp : interpolators_)
    interp->swapSlices();
}

void NoiseChunk::stopInterpolation() {
  if (!interpolating_)
    throw std::runtime_error("Stopping NoiseChunk interpolation twice");
  interpolating_ = false;
}

std::span<const double> NoiseChunk::directFinalCellValues() const noexcept {
  if (!finalCellCache_)
    return {};
  return finalCellCache_->values;
}

bool NoiseChunk::isCellProvedAir(int cellYIndex, int cellZIndex,
                                 int basePosY) const noexcept {
  if (!hasNonPositiveProof_ || !aquifer_)
    return false;
  if (basePosY <= aquifer_->skipSamplingAboveY())
    return false;
  if (!aquifer_->isGlobalAirAtOrAbove(basePosY))
    return false;
  if (hasActiveBeardifier_ && beardifier_ && beardifier_->custom) {
    const int minX = cellStartBlockX_;
    const int minZ = (firstCellZ_ + cellZIndex) * cellWidth_;
    if (beardifier_->custom->intersectsBox(
            minX, basePosY, minZ, minX + cellWidth_ - 1,
            basePosY + cellHeight_ - 1, minZ + cellWidth_ - 1)) {
      return false;
    }
  }
  for (std::size_t idx : provingInterpIndices_) {
    if (!interpolators_[idx]->allEightCornersNonPositive(cellYIndex,
                                                         cellZIndex)) {
      return false;
    }
  }
  return true;
}

void NoiseChunk::prepareVeinInterpolatorsFor(int x, int y, int z) {
  if (veinInterpStart_ >= veinInterpEnd_)
    return;
  // 与 OreVeinifier 的首个早退条件一致：区间外不会读取矿脉插值器。
  if (y < -60 || y > 50 || (y > -8 && y < 0))
    return;
  inCellX_ = x - cellStartBlockX_;
  inCellY_ = y - cellStartBlockY_;
  inCellZ_ = z - cellStartBlockZ_;
  const double factorY =
      static_cast<double>(inCellY_) / static_cast<double>(cellHeight_);
  const double factorX =
      static_cast<double>(inCellX_) / static_cast<double>(cellWidth_);
  const double factorZ =
      static_cast<double>(inCellZ_) / static_cast<double>(cellWidth_);
  for (std::size_t i = veinInterpStart_; i < veinInterpEnd_; ++i) {
    interpolators_[i]->updateForY(factorY);
    interpolators_[i]->updateForX(factorX);
    interpolators_[i]->updateForZ(factorZ);
  }
}

std::optional<BlockState> NoiseChunk::computeSubstanceFast(int x, int y, int z,
                                                           double density) {
  const DensityFunctionContext ctx{x, y, z, this, nullptr, activeBlender()};
  if (auto state = aquifer_->computeSubstance(ctx, density); state.has_value()) {
    return state;
  }
  if (!cellHasOreVein_)
    return std::nullopt;
  prepareVeinInterpolatorsFor(x, y, z);
  return oreVeinifier_(ctx);
}

std::optional<BlockState> NoiseChunk::getInterpolatedState() {
  const DensityFunctionContext ctx = currentContext();
  if (auto state =
          aquifer_->computeSubstance(ctx, fullNoiseDensity_->compute(ctx));
      state.has_value()) {
    return state;
  }
  if (!oreVeinifier_ || !cellHasOreVein_)
    return std::nullopt;
  prepareVeinInterpolatorsFor(ctx.blockX, ctx.blockY, ctx.blockZ);
  return oreVeinifier_(ctx);
}

double NoiseChunk::getInterpolatedDensity() {
  return fullNoiseDensity_ ? fullNoiseDensity_->compute(currentContext()) : 0.0;
}

int NoiseChunk::evaluateColumnHeight(int blockX, int blockZ, HeightmapType type,
                                     const BlockState &defaultBlock) {
  if (cellCountY_ <= 0)
    return minY_;
  const int startX = firstCellX_ * cellWidth_;
  const int startZ = firstCellZ_ * cellWidth_;
  const double fx =
      static_cast<double>(blockX - startX) / static_cast<double>(cellWidth_);
  const double fz =
      static_cast<double>(blockZ - startZ) / static_cast<double>(cellWidth_);
  const int relX = blockX - startX;
  const int relZ = blockZ - startZ;

  const std::size_t nInterp = interpolators_.size();
  std::array<double, 64> topStack{};
  std::array<double, 64> botStack{};
  std::array<double, 16> y00Stack{}, y01Stack{}, y10Stack{}, y11Stack{};
  std::vector<double> topHeap, botHeap, y00Heap, y01Heap, y10Heap, y11Heap;
  double *topPtr = topStack.data();
  double *botPtr = botStack.data();
  double *y00Ptr = y00Stack.data();
  double *y01Ptr = y01Stack.data();
  double *y10Ptr = y10Stack.data();
  double *y11Ptr = y11Stack.data();
  if (nInterp > 16) {
    topHeap.resize(nInterp * 4);
    botHeap.resize(nInterp * 4);
    y00Heap.resize(nInterp);
    y01Heap.resize(nInterp);
    y10Heap.resize(nInterp);
    y11Heap.resize(nInterp);
    topPtr = topHeap.data();
    botPtr = botHeap.data();
    y00Ptr = y00Heap.data();
    y01Ptr = y01Heap.data();
    y10Ptr = y10Heap.data();
    y11Ptr = y11Heap.data();
  }

  interpolating_ = true;
  fillingCell_ = false;
  interpolationCounter_ = 0;

  const int cornerX[4] = {startX, startX + cellWidth_, startX,
                          startX + cellWidth_};
  const int cornerZ[4] = {startZ, startZ, startZ + cellWidth_,
                          startZ + cellWidth_};

  if (hasNonPositiveProof_ && !hasActiveBeardifier_ && aquifer_ &&
      cellCountY_ + 1 <= 65 && provingInterpIndices_.size() <= 4) {
    class ColumnStripProvider final : public DensityContextProvider {
    public:
      ColumnStripProvider(NoiseChunk &owner, int bx, int bz, int stripLo,
                          int baseY, int stepY) noexcept
          : owner_(owner), bx_(bx), bz_(bz), stripLo_(stripLo), baseY_(baseY),
            stepY_(stepY) {}
      DensityFunctionContext forIndex(int index) override {
        owner_.cellStartBlockY_ = baseY_ + index * stepY_;
        ++owner_.interpolationCounter_;
        owner_.inCellY_ = 0;
        owner_.arrayIndex_ = static_cast<std::size_t>(stripLo_ + index);
        return owner_.currentContext();
      }
      void fillAllDirectly(double *output, std::size_t count,
                           const DensityNode &node) override {
        for (std::size_t i = 0; i < count; ++i)
          output[i] = node.compute(forIndex(static_cast<int>(i)));
      }
      const Blender *blender() const noexcept override {
        return owner_.activeBlender();
      }
      bool sliceColumnParams(int &blockX, int &blockZ, int &baseY,
                             int &stepY) const noexcept override {
        blockX = bx_;
        blockZ = bz_;
        baseY = baseY_;
        stepY = stepY_;
        return true;
      }
      std::size_t sliceOffset() const noexcept override {
        return static_cast<std::size_t>(stripLo_);
      }

    private:
      NoiseChunk &owner_;
      int bx_ = 0;
      int bz_ = 0;
      int stripLo_ = 0;
      int baseY_ = 0;
      int stepY_ = 0;
    };

    const std::size_t nProving = provingInterpIndices_.size();
    bool isProving[64]{};
    for (std::size_t p = 0; p < nProving; ++p) {
      if (provingInterpIndices_[p] < 64)
        isProving[provingInterpIndices_[p]] = true;
    }
    const bool hasOtherInterps = (nInterp > nProving);
    double provingBuf[4][4][65];
    int loadedMinPlane = cellCountY_ + 1;
    int otherTopPlane = -1;
    int otherBotPlane = -1;

    auto ensureProvingLoaded = [&](int neededPlane) {
      if (neededPlane >= loadedMinPlane)
        return;
      const int stripHi = loadedMinPlane;
      const int stripLo = std::max(0, std::min(neededPlane, stripHi - 8));
      const std::size_t stripLen = static_cast<std::size_t>(stripHi - stripLo);
      const int stripBaseY = (stripLo + cellNoiseMinY_) * cellHeight_;
      for (int c = 0; c < 4; ++c) {
        cellStartBlockX_ = cornerX[c];
        cellStartBlockZ_ = cornerZ[c];
        inCellX_ = 0;
        inCellZ_ = 0;
        ++arrayInterpolationCounter_;
        ColumnStripProvider strip(*this, cornerX[c], cornerZ[c], stripLo,
                                  stripBaseY, cellHeight_);
        for (std::size_t p = 0; p < nProving; ++p) {
          interpolators_[provingInterpIndices_[p]]->noiseFiller->fillArray(
              &provingBuf[p][c][stripLo], stripLen, strip);
        }
      }
      ++arrayInterpolationCounter_;
      loadedMinPlane = stripLo;
    };

    auto evalOtherPlane = [&](int cy, double *dst) {
      if (!hasOtherInterps)
        return;
      const int blockY = (cy + cellNoiseMinY_) * cellHeight_;
      for (int c = 0; c < 4; ++c) {
        cellStartBlockX_ = cornerX[c];
        cellStartBlockY_ = blockY;
        cellStartBlockZ_ = cornerZ[c];
        inCellX_ = 0;
        inCellY_ = 0;
        inCellZ_ = 0;
        ++interpolationCounter_;
        const DensityFunctionContext ctx = currentContext();
        for (std::size_t k = 0; k < nInterp; ++k) {
          if (k < 64 && isProving[k])
            continue;
          dst[k * 4 + static_cast<std::size_t>(c)] =
              interpolators_[k]->noiseFiller->compute(ctx);
        }
      }
    };

    const int skipAboveY = aquifer_->skipSamplingAboveY();
    for (int cellYIndex = cellCountY_ - 1; cellYIndex >= 0; --cellYIndex) {
      ensureProvingLoaded(cellYIndex);
      bool allProvingNonPos = true;
      for (std::size_t p = 0; p < nProving && allProvingNonPos; ++p) {
        for (int c = 0; c < 4; ++c) {
          const double v0 = provingBuf[p][c][cellYIndex];
          const double v1 = provingBuf[p][c][cellYIndex + 1];
          if (!(std::isfinite(v0) && v0 <= 0.0 && std::isfinite(v1) &&
                v1 <= 0.0)) {
            allProvingNonPos = false;
            break;
          }
        }
      }

      const int basePosY = (cellYIndex + cellNoiseMinY_) * cellHeight_;
      if (allProvingNonPos && basePosY > skipAboveY) {
        if (aquifer_->isGlobalAirAtOrAbove(basePosY))
          continue;
        for (int yInCell = cellHeight_ - 1; yInCell >= 0; --yInCell) {
          const int posY = basePosY + yInCell;
          const BlockState state = aquifer_->globalFluidAt(posY);
          if (heightmapMatches(type, state)) {
            interpolating_ = false;
            return posY + 1;
          }
        }
        continue;
      }

      if (hasOtherInterps) {
        if (otherTopPlane != cellYIndex + 1) {
          if (otherBotPlane == cellYIndex + 1) {
            std::swap(topPtr, botPtr);
            std::swap(otherTopPlane, otherBotPlane);
          } else {
            evalOtherPlane(cellYIndex + 1, topPtr);
            otherTopPlane = cellYIndex + 1;
          }
        }
        if (otherBotPlane != cellYIndex) {
          evalOtherPlane(cellYIndex, botPtr);
          otherBotPlane = cellYIndex;
        }
      }

      for (std::size_t p = 0; p < nProving; ++p) {
        const std::size_t k = provingInterpIndices_[p];
        for (int c = 0; c < 4; ++c) {
          botPtr[k * 4 + static_cast<std::size_t>(c)] =
              provingBuf[p][c][cellYIndex];
          topPtr[k * 4 + static_cast<std::size_t>(c)] =
              provingBuf[p][c][cellYIndex + 1];
        }
      }

      for (std::size_t k = 0; k < nInterp; ++k) {
        const double *b = botPtr + k * 4;
        const double *t = topPtr + k * 4;
        y00Ptr[k] = worldgen_math::lerp(fx, b[0], b[1]);
        y01Ptr[k] = worldgen_math::lerp(fx, t[0], t[1]);
        y10Ptr[k] = worldgen_math::lerp(fx, b[2], b[3]);
        y11Ptr[k] = worldgen_math::lerp(fx, t[2], t[3]);
      }

      cellStartBlockX_ = startX;
      cellStartBlockY_ = basePosY;
      cellStartBlockZ_ = startZ;
      inCellX_ = relX;
      inCellZ_ = relZ;

      for (int yInCell = cellHeight_ - 1; yInCell >= 0; --yInCell) {
        const int posY = basePosY + yInCell;
        const double fy =
            static_cast<double>(yInCell) / static_cast<double>(cellHeight_);
        inCellY_ = yInCell;
        ++interpolationCounter_;
        for (std::size_t k = 0; k < nInterp; ++k) {
          const double z0 = worldgen_math::lerp(fy, y00Ptr[k], y01Ptr[k]);
          const double z1 = worldgen_math::lerp(fy, y10Ptr[k], y11Ptr[k]);
          interpolators_[k]->value = worldgen_math::lerp(fz, z0, z1);
        }
        const DensityFunctionContext ctx{blockX, posY, blockZ, this, nullptr,
                                         activeBlender()};
        const double density = fullNoiseDensity_->compute(ctx);
        const std::optional<BlockState> optState =
            aquifer_->computeSubstance(ctx, density);
        const BlockState &state = optState ? *optState : defaultBlock;
        if (heightmapMatches(type, state)) {
          interpolating_ = false;
          return posY + 1;
        }
      }
    }

    interpolating_ = false;
    return minY_;
  }

  auto evalPlane = [&](int cy, double *dst) {
    if (nInterp == 0)
      return;
    const int blockY = (cy + cellNoiseMinY_) * cellHeight_;
    for (int c = 0; c < 4; ++c) {
      cellStartBlockX_ = cornerX[c];
      cellStartBlockY_ = blockY;
      cellStartBlockZ_ = cornerZ[c];
      inCellX_ = 0;
      inCellY_ = 0;
      inCellZ_ = 0;
      ++interpolationCounter_;
      const DensityFunctionContext ctx = currentContext();
      for (std::size_t k = 0; k < nInterp; ++k) {
        dst[k * 4 + static_cast<std::size_t>(c)] =
            interpolators_[k]->noiseFiller->compute(ctx);
      }
    }
  };

  evalPlane(cellCountY_, topPtr);

  for (int cellYIndex = cellCountY_ - 1; cellYIndex >= 0; --cellYIndex) {
    evalPlane(cellYIndex, botPtr);

    for (std::size_t k = 0; k < nInterp; ++k) {
      const double *b = botPtr + k * 4;
      const double *t = topPtr + k * 4;
      y00Ptr[k] = worldgen_math::lerp(fx, b[0], b[1]);
      y01Ptr[k] = worldgen_math::lerp(fx, t[0], t[1]);
      y10Ptr[k] = worldgen_math::lerp(fx, b[2], b[3]);
      y11Ptr[k] = worldgen_math::lerp(fx, t[2], t[3]);
    }

    cellStartBlockX_ = startX;
    cellStartBlockY_ = (cellYIndex + cellNoiseMinY_) * cellHeight_;
    cellStartBlockZ_ = startZ;
    inCellX_ = relX;
    inCellZ_ = relZ;

    for (int yInCell = cellHeight_ - 1; yInCell >= 0; --yInCell) {
      const int posY = cellStartBlockY_ + yInCell;
      const double fy =
          static_cast<double>(yInCell) / static_cast<double>(cellHeight_);
      inCellY_ = yInCell;
      ++interpolationCounter_;
      for (std::size_t k = 0; k < nInterp; ++k) {
        const double z0 = worldgen_math::lerp(fy, y00Ptr[k], y01Ptr[k]);
        const double z1 = worldgen_math::lerp(fy, y10Ptr[k], y11Ptr[k]);
        interpolators_[k]->value = worldgen_math::lerp(fz, z0, z1);
      }
      const DensityFunctionContext ctx{blockX, posY, blockZ, this, nullptr,
                                       activeBlender()};
      const double density = fullNoiseDensity_->compute(ctx);
      const std::optional<BlockState> optState =
          aquifer_->computeSubstance(ctx, density);
      const BlockState &state = optState ? *optState : defaultBlock;
      if (heightmapMatches(type, state)) {
        interpolating_ = false;
        return posY + 1;
      }
    }
    std::swap(topPtr, botPtr);
  }

  interpolating_ = false;
  return minY_;
}

} // namespace tuff::worldgen
