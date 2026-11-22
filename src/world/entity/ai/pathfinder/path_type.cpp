#include "redstone/world/entity/ai/pathfinder/path_type.hpp"

namespace redstone {

std::string_view pathTypeName(PathType type) noexcept {
  switch (type) {
  case PathType::BLOCKED:
    return "BLOCKED";
  case PathType::OPEN:
    return "OPEN";
  case PathType::WALKABLE:
    return "WALKABLE";
  case PathType::WALKABLE_DOOR:
    return "WALKABLE_DOOR";
  case PathType::TRAPDOOR:
    return "TRAPDOOR";
  case PathType::POWDER_SNOW:
    return "POWDER_SNOW";
  case PathType::ON_TOP_OF_POWDER_SNOW:
    return "ON_TOP_OF_POWDER_SNOW";
  case PathType::FENCE:
    return "FENCE";
  case PathType::LAVA:
    return "LAVA";
  case PathType::WATER:
    return "WATER";
  case PathType::WATER_BORDER:
    return "WATER_BORDER";
  case PathType::RAIL:
    return "RAIL";
  case PathType::UNPASSABLE_RAIL:
    return "UNPASSABLE_RAIL";
  case PathType::FIRE_IN_NEIGHBOR:
    return "FIRE_IN_NEIGHBOR";
  case PathType::FIRE:
    return "FIRE";
  case PathType::DAMAGING_IN_NEIGHBOR:
    return "DAMAGING_IN_NEIGHBOR";
  case PathType::DAMAGING:
    return "DAMAGING";
  case PathType::DOOR_OPEN:
    return "DOOR_OPEN";
  case PathType::DOOR_WOOD_CLOSED:
    return "DOOR_WOOD_CLOSED";
  case PathType::DOOR_IRON_CLOSED:
    return "DOOR_IRON_CLOSED";
  case PathType::BREACH:
    return "BREACH";
  case PathType::LEAVES:
    return "LEAVES";
  case PathType::STICKY_HONEY:
    return "STICKY_HONEY";
  case PathType::COCOA:
    return "COCOA";
  case PathType::DAMAGE_CAUTIOUS:
    return "DAMAGE_CAUTIOUS";
  case PathType::ON_TOP_OF_TRAPDOOR:
    return "ON_TOP_OF_TRAPDOOR";
  case PathType::BIG_MOBS_CLOSE_TO_DANGER:
    return "BIG_MOBS_CLOSE_TO_DANGER";
  case PathType::Count:
    return "Count";
  }
  return "UNKNOWN";
}

const PathfindingMalusTable &defaultPathfindingMalusTable() noexcept {
  static const PathfindingMalusTable kDefault;
  return kDefault;
}

} // namespace redstone
