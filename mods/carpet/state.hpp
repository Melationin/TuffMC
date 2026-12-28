#pragma once
#include <tuff/world/level/world.hpp>
#include <chrono>
#include <map>
namespace tuff::carpet {
struct Counter {
  std::map<std::string, std::int64_t> items;
  std::optional<std::int64_t> start;
  std::chrono::steady_clock::time_point realStart;
  void reset(World &level) {
    items.clear();
    start = level.gameTime();
    realStart = std::chrono::steady_clock::now();
  }
};

inline constexpr std::string_view colors[] = {
    "white", "orange", "magenta", "light_blue", "yellow", "lime", "pink",
    "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
// One simulation thread per TUFF server. Counters span all its dimensions.
inline std::array<Counter, std::size(colors)> counters;
inline bool hopperCounters = false;
inline bool tntPrimerMomentumRemoved = false;
inline bool xpNoCooldown = false;
inline bool tntDoNotUpdate = false;
inline bool explosionNoBlockDamage = false;

inline double hardcodeTNTangle = -1;
} // namespace tuff::carpet
