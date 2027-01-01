#pragma once
#include "action.hpp"
#include "tuff/world/entity/entity_base.hpp"
#include <cmath>

namespace tuff::plugin {
// Report actual displacement after physics or an inbound batch. Neither
// resimulate a tick nor expose unfinished collision state to the listener.
inline void vehicleMoved(World &world, Entity &vehicle, Vec3 from, bool network = false) {
  const auto to = vehicle.position;
  if (vehicle.isRemoved() || (from.x == to.x && from.y == to.y && from.z == to.z))
    return;
  Action moved(world, &vehicle, TP_VEHICLE_MOVE);
  if (!moved) return;
  moved.pos = {int(std::floor(from.x)), int(std::floor(from.y)), int(std::floor(from.z))};
  moved.text = vehicle.typeName();
  moved.value = vehicle.id;
  moved.flags = network ? 1u : 0u;
  moved.destination = {to.x, to.y, to.z};
  moved.finish(true);
}
} // namespace tuff::plugin
