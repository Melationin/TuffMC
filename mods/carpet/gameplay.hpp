#pragma once

#include <charconv>
#include <string>

namespace tuff::carpet {
inline bool renewableSponges = false;
inline bool renewableBlackstone = false;
inline bool renewableDeepslate = false;
inline bool silverFishDropGravel = false;
inline bool desertShrubs = false;
inline bool moreBlueSkulls = false;
inline bool lightningKillsDropsFix = false;
inline bool missingTools = false;
inline int maxEntityCollisions = 0;
inline std::string stackableShulkerBoxes = "false";
inline std::string thickFungusGrowth = "false";

// The setting is also writable by configuration reloads. Derive the limit
// from the live string instead of keeping a second, potentially stale value.
inline int shulkerStackLimit() {
  const auto &value = stackableShulkerBoxes;
  if (value == "true")
    return 64;
  int count = 0;
  const auto *end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, count);
  return parsed.ec == std::errc{} && parsed.ptr == end && count >= 2 && count <= 64
             ? count
             : 1;
}
} // namespace tuff::carpet
