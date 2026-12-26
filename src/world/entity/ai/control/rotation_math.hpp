#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace tuff::ai_control {
// Mth.atan2 quantizes the normalized sine to 1/256 and corrects
// the residual. Every tick feeds the resulting yaw back into thrust.
inline double atan2Radians(double y, double x) {
  const double d2 = x * x + y * y;
  if (!std::isfinite(d2))
    return std::atan2(y, x);
  const bool steep = std::abs(y) > std::abs(x);
  double inv = std::bit_cast<double>(6910469410427058090ULL -
                                     (std::bit_cast<std::uint64_t>(d2) >> 1));
  inv *= 1.5 - 0.5 * d2 * inv * inv;
  const double u = std::abs(steep ? y : x) * inv;
  const double v = std::abs(steep ? x : y) * inv;
  struct Entry {
    double angle, cosine;
  };
  static const auto table = [] {
    std::array<Entry, 257> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
      const double angle = std::asin(static_cast<double>(i) / 256.0);
      values[i] = {angle, std::cos(angle)};
    }
    return values;
  }();
  const auto index = static_cast<unsigned>(std::nearbyint(v * 256.0));
  const auto [base, cosine] = table[index];
  const double r = v * cosine - u * (index / 256.0);
  double angle = base + (6.0 + r * r) * r * (1.0 / 6.0);
  if (steep)
    angle = std::numbers::pi / 2.0 - angle;
  if (x < 0.0)
    angle = std::numbers::pi - angle;
  return y < 0.0 ? -angle : angle;
}

inline float atan2Degrees(double y, double x) {
  constexpr float degrees = 180.0f / std::numbers::pi_v<float>;
  return static_cast<float>(atan2Radians(y, x) * degrees);
}
} // namespace tuff::ai_control
