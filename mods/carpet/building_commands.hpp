#pragma once
#include "common.hpp"
#include "building.hpp"
#include "state.hpp"

namespace tuff::carpet {
inline void install_building(Dispatcher &) {
  // Building rules extend existing commands and normal player interactions.
  carpetAction = [](World &world, Pos pos, std::string_view id) -> std::string {
    if (!carpets || !hopperCounters ||
        (id != "minecraft:red_carpet" && id != "minecraft:green_carpet"))
      return {};
    auto wool = world.getBlock(pos.relative(Direction::Down)).nameView();
    if (!wool.starts_with("minecraft:") || !wool.ends_with("_wool"))
      return {};
    wool.remove_prefix(10);
    wool.remove_suffix(5);
    for (std::size_t i = 0; i < counters.size(); ++i) {
      if (colors[i] != wool)
        continue;
      auto &counter = counters[i];
      if (id == "minecraft:red_carpet") {
        counter.reset(world);
        return std::string(wool) + " counter reset";
      }
      std::int64_t total = 0;
      std::string detail;
      for (const auto &[item, count] : counter.items) {
        total += count;
        detail += "\n" + item + " x " + std::to_string(count);
      }
      const auto elapsed = world.gameTime() - counter.start.value_or(world.gameTime());
      const auto rate = std::llround(total * 72000.0 / std::max<std::int64_t>(1, elapsed));
      return std::string(wool) + ": " + std::to_string(total) + " items, " +
             std::to_string(rate) + "/h" + detail;
    }
    return {};
  };
}
} // namespace tuff::carpet
