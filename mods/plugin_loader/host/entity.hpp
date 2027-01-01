#pragma once
#include <tuff_plugin/entity.h>
#include <functional>

namespace tuff { class Entity; class World; struct Vec3; }

namespace tuff::plugin {
class Game;
// The server owns connection lookup, residency demand, respawn and packet flush.
// Unlike /tp, a missing destination level must never fall back to local movement.
struct PlayerTravelBinding {
  using Transfer = std::function<bool(Entity &, World &, Vec3, float, float)>;
  explicit PlayerTravelBinding(Transfer);
  ~PlayerTravelBinding();
  PlayerTravelBinding(const PlayerTravelBinding &) = delete;
  PlayerTravelBinding &operator=(const PlayerTravelBinding &) = delete;
};
bool requestDismount(Entity &);
void installEntity(TpEntityApi &, Game &);
} // namespace tuff::plugin
