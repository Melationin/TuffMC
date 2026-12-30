#pragma once

#include <cstdint>
#include <string_view>

namespace tuff::servux {
enum class Mode { Auto, Legacy, Modern };
inline constexpr std::string_view name(Mode mode) {
  return mode == Mode::Legacy   ? "legacy"
         : mode == Mode::Modern ? "modern"
                                : "auto";
}

// Both command execution and play payload dispatch run on the world thread.
struct Settings {
  Mode mode = Mode::Auto;
  bool publicNbt = false;
  std::uint64_t revision = 1;
};
inline Settings settings;
} // namespace tuff::servux
