#pragma once

#include "tuff/core/geometry.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace tuff::explosion {
inline constexpr std::size_t kRayCount = 1352;
inline constexpr float kStep = 0.3f;

// 预计算原版爆炸射线遍历的 1352 个固定步进向量（16x16x16 立方体外壳各格点归一化后乘以 0.3），
// 存在原因：避免每次爆炸重复做 1352 次开方归一化，同时锁定原版射线顺序。
inline const std::array<Vec3, kRayCount> &explosionSteps() {
  static const auto steps = [] {
    std::array<Vec3, kRayCount> result;
    std::size_t index = 0;
    // 保持原版外壳格点遍历顺序与精确的归一化计算次序，确保爆炸破坏范围与原版一致。
    for (int x = 0; x < 16; ++x)
      for (int y = 0; y < 16; ++y)
        for (int z = 0; z < 16; ++z) {
          if (x != 0 && x != 15 && y != 0 && y != 15 && z != 0 && z != 15)
            continue;
          // ServerExplosion computes the components as floats before widening.
          double dx = x / 15.0f * 2.0f - 1.0f;
          double dy = y / 15.0f * 2.0f - 1.0f;
          double dz = z / 15.0f * 2.0f - 1.0f;
          const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
          dx /= length;
          dy /= length;
          dz /= length;
          result[index++] = {dx * kStep, dy * kStep, dz * kStep};
        }
    return result;
  }();
  return steps;
}

// ServerExplosion.java:137-155 rounds the random product before adding
// 0.7F. Keep that rounding even when the compiler can contract to an FMA.
inline float initialRayPower(float radius, float sample) noexcept {
  const volatile float variation = sample * 0.6f;
  return radius * (0.7f + variation);
}

inline constexpr float kRayDecay = 0.22500001f;

// Conservative air step estimate for host-specific scan margins.
inline double airStepEstimate(float radius) noexcept {
  return std::floor((static_cast<double>(radius) * 1.300001) / 0.22500001);
}

inline bool hasFluid(const BlockState &state) noexcept {
  // Includes inherent source water in kelp, seagrass and bubble columns.
  return blockStateHasFluid(state.id());
}

template <class State>
inline float defaultResistance(const State &state, bool fluid) {
  return static_cast<float>(std::max(
      static_cast<double>(blockMetadata(state).explosionResistance),
      fluid ? 100.0 : 0.0));
}

inline constexpr float resistanceLoss(float resistance) noexcept {
  return (resistance + 0.3f) * kStep;
}

// Hosts apply resistance and inspect the remaining power before advancing.
// Keep the step by value across callbacks and sample the RNG once per ray.
struct Ray {
  Vec3 position;
  Vec3 step;
  float power;

  Ray(Vec3 center, Vec3 delta, float radius, float sample) noexcept
      : position(center), step(delta), power(initialRayPower(radius, sample)) {}

  void advance() noexcept {
    position = position + step;
    power -= kRayDecay;
  }
};
} // namespace tuff::explosion
