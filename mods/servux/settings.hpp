#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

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

// Commands live in tuff_core. Session-owned tasks live in tuff_protocol.
// Keep only weak cancellation handles here, never a socket or world pointer.
struct Cancellation {
  std::string owner;
  bool requested = false;
};
inline std::vector<std::weak_ptr<Cancellation>> cancellations;
} // namespace tuff::servux
