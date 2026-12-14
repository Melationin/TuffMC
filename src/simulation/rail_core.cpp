#include "tuff/simulation/rail_core.hpp"

namespace tuff {

RailShape railShapeFromName(std::string_view name) {
  if (name == "east_west")
    return RailShape::EastWest;
  if (name == "ascending_east")
    return RailShape::AscendingEast;
  if (name == "ascending_west")
    return RailShape::AscendingWest;
  if (name == "ascending_north")
    return RailShape::AscendingNorth;
  if (name == "ascending_south")
    return RailShape::AscendingSouth;
  if (name == "south_east")
    return RailShape::SouthEast;
  if (name == "south_west")
    return RailShape::SouthWest;
  if (name == "north_west")
    return RailShape::NorthWest;
  if (name == "north_east")
    return RailShape::NorthEast;
  return RailShape::NorthSouth;
}

std::string railShapeName(RailShape shape) {
  switch (shape) {
  case RailShape::EastWest:
    return "east_west";
  case RailShape::AscendingEast:
    return "ascending_east";
  case RailShape::AscendingWest:
    return "ascending_west";
  case RailShape::AscendingNorth:
    return "ascending_north";
  case RailShape::AscendingSouth:
    return "ascending_south";
  case RailShape::SouthEast:
    return "south_east";
  case RailShape::SouthWest:
    return "south_west";
  case RailShape::NorthWest:
    return "north_west";
  case RailShape::NorthEast:
    return "north_east";
  case RailShape::NorthSouth:
  default:
    return "north_south";
  }
}

bool railShapeIsSlope(RailShape shape) {
  return shape == RailShape::AscendingEast ||
         shape == RailShape::AscendingWest ||
         shape == RailShape::AscendingNorth ||
         shape == RailShape::AscendingSouth;
}

RailShape railShapeOf(const BlockState &state) {
  return static_cast<RailShape>(propertyValue(
      state, PropertyKind::Shape,
      static_cast<std::uint32_t>(RailShape::NorthSouth)));
}

bool railIsStraight(const BlockState &state) {
  return !state.is(Blocks::RAIL);
}

int railSignal(const BlockState &state) {
  return state.is(Blocks::DETECTOR_RAIL) && poweredOf(state) ? 15 : 0;
}

std::pair<Pos, Pos> railExits(RailShape shape) {
  switch (shape) {
  case RailShape::NorthSouth:
    return {{0, 0, -1}, {0, 0, 1}};
  case RailShape::EastWest:
    return {{-1, 0, 0}, {1, 0, 0}};
  case RailShape::AscendingEast:
    return {{-1, -1, 0}, {1, 0, 0}};
  case RailShape::AscendingWest:
    return {{-1, 0, 0}, {1, -1, 0}};
  case RailShape::AscendingNorth:
    return {{0, 0, -1}, {0, -1, 1}};
  case RailShape::AscendingSouth:
    return {{0, -1, -1}, {0, 0, 1}};
  case RailShape::SouthEast:
    return {{0, 0, 1}, {1, 0, 0}};
  case RailShape::SouthWest:
    return {{0, 0, 1}, {-1, 0, 0}};
  case RailShape::NorthWest:
    return {{-1, 0, 0}, {0, 0, -1}};
  case RailShape::NorthEast:
    return {{1, 0, 0}, {0, 0, -1}};
  }
  return {{0, 0, -1}, {0, 0, 1}};
}

} // namespace tuff
