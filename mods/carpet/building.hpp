#pragma once
#include <tuff/core/pos.hpp>
#include <tuff/world/block/block.hpp>
#include <tuff/world/block/property.hpp>
#include <string>

namespace tuff::carpet {
inline bool fillUpdates = true;
inline bool interactionUpdates = true;
inline int structureBlockLimit = 48;
inline std::string structureBlockIgnored = "minecraft:structure_void";
inline int forceloadLimit = 256;
inline bool flippinCactus = false;
inline bool carpets = false;

// Keep client notifications, skip neighbour/shape, pre-removal and onPlace.
inline constexpr int quietFlags(int flags) {
  return (flags & ~1) | 16 | 256 | 512;
}

// Installed alongside the dispatcher, keeping the mixin declarations out of
// engine translation units. An empty result means no carpet action applies.
inline std::string (*carpetAction)(World &, Pos, std::string_view) = nullptr;

inline BlockState cactusRotation(BlockState state, Direction face,
                                float x, float y, float z) {
  const auto &b = state.block();
  const auto name = state.nameView();
  const auto facing = state.getView("facing");
  const auto clockwise = Rotation::Clockwise90;
  if (b.isBed())
    return state;
  if (b.isRail())
    return b.rotate(state, clockwise);
  if (name == "minecraft:observer" || name == "minecraft:end_rod" ||
      name == "minecraft:dispenser" || name == "minecraft:dropper" ||
      name == "minecraft:piston" || name == "minecraft:sticky_piston") {
    if (state.getView("extended") == "true")
      return state;
    for (auto d : {Direction::Down, Direction::Up, Direction::North,
                   Direction::South, Direction::West, Direction::East})
      if (directionNameView(d) == facing)
        return state.with("facing", directionNameView(opposite(d)));
    return state;
  }
  if (b.isSlab()) {
    const auto type = state.getView("type");
    return type == "double" ? state :
        state.with("type", type == "top" ? "bottom" : "top");
  }
  if (b.isStairs()) {
    if ((face == Direction::Up && y == 1) || (face == Direction::Down && y == 0))
      return state.with("half", state.getView("half") == "top" ? "bottom" : "top");
    const bool ccw = (face == Direction::North && x <= .5f) ||
                     (face == Direction::South && x > .5f) ||
                     (face == Direction::East && z <= .5f) ||
                     (face == Direction::West && z > .5f);
    return b.rotate(state, ccw ? Rotation::Counterclockwise90 : clockwise);
  }
  if (b.isRotatedPillar()) {
    const auto axis = state.getView("axis");
    return state.with("axis", axis == "x" ? "z" : axis == "y" ? "x" : "y");
  }
  if (name == "minecraft:hopper")
    return facing == "down" ? state : b.rotate(state, clockwise);
  const auto *prop = b.stateDefinition().find("facing");
  if (prop && prop->values().size() == 4)
    return b.rotate(state, clockwise);
  return state;
}
} // namespace tuff::carpet
