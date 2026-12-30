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

// A Fabric receiver advertisement is not a Servux version negotiation.
// Keep command access independent of the lifetime of the owning Session.
struct LitematicaLink {
  std::string owner;
  bool advertised = false, declined = false;
  Mode codec = Mode::Auto, retry = Mode::Auto;
  enum Stage {
    Waiting,
    Offered,
    Requested,
    Active,
    Unsupported
  } stage = Waiting;
  std::int64_t offerAt = 0, cooldown = 0;

  std::string status() const {
    std::string out = " | litematics = ";
    if (stage == Unsupported)
      return out + "unsupported version";
    if (stage == Waiting)
      return out + (declined     ? "unregistered"
                    : advertised ? "advertised"
                                 : "waiting");
    out += name(codec);
    if (settings.mode != Mode::Auto && codec != settings.mode)
      return out + " suspended";
    return out + (stage == Offered     ? " offered"
                  : stage == Requested ? " requested"
                                       : " active");
  }
};
inline std::vector<std::weak_ptr<LitematicaLink>> links;
inline std::shared_ptr<LitematicaLink> playerLink(std::string_view owner) {
  for (auto it = links.rbegin(); it != links.rend(); ++it)
    if (auto link = it->lock(); link && link->owner == owner)
      return link;
  return {};
}

// Commands live in tuff_core. Session-owned tasks live in tuff_protocol.
// Keep only weak cancellation handles here, never a socket or world pointer.
struct Cancellation {
  std::string owner;
  bool requested = false;
};
inline std::vector<std::weak_ptr<Cancellation>> cancellations;
} // namespace tuff::servux
