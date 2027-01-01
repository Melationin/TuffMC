#pragma once
#include "interaction.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include <cmath>
#include <optional>

namespace tuff::plugin {
// Only at fresh item-use call sites. shoot() itself can run before ownership,
// inherited velocity, or even the decision to register an entity is final.
struct ProjectileLaunch {
  Action launch;
  std::optional<Action> bow;
  ServerPlayer *player;

  ProjectileLaunch(World &world, ServerPlayer *owner, const Projectile &shot,
                   std::string_view item, bool mainHand, bool weapon = false)
      : launch(world, owner, TP_PROJECTILE_LAUNCH), player(owner) {
    auto describe = [&](Action &a) {
      if (!a) return;
      a.uuid = shot.uuid; // assigned by World on successful registration
      a.text = shot.typeName();
      a.data = item;
      a.pos = shot.blockPosition();
      a.flags = mainHand ? 0u : 1u;
      const auto v = shot.deltaMovement;
      a.destination = {v.x, v.y, v.z};
      a.value = std::sqrt(v.lengthSqr());
    };
    if (weapon)
      describe(bow.emplace(world, owner, TP_SHOOT_BOW));
    describe(launch);
  }

  bool allow() {
    const bool shoot = !bow || bow->allow();
    if (shoot && launch.allow()) return true;
    if (shoot && bow) bow->finish(false);
    if (player) Prediction::deny(player->gameModeController(launch.world));
    return false;
  }

  void finish(const Entity *added) {
    if (added) {
      launch.uuid = added->uuid;
      if (bow) bow->uuid = added->uuid;
    }
    launch.finish(added != nullptr);
    if (bow) bow->finish(added != nullptr);
  }
};

// Snapshot before impact callbacks can remove the projectile or its target.
// flags = target runtime id (zero for a block), uuid = projectile UUID.
inline void describeImpact(Action &a, Projectile &shot, Vec3 contact, Pos pos,
                           std::string_view target, int targetId = 0) {
  a.uuid = shot.uuid;
  a.text = shot.typeName();
  a.data = target;
  a.pos = pos;
  a.flags = static_cast<uint32_t>(targetId);
  a.destination = {contact.x, contact.y, contact.z};
  a.value = std::sqrt(shot.deltaMovement.lengthSqr());
}

inline ProjectileDeflection cancelImpact(World &world, Projectile &shot) {
  // A plain return would reselect the same target in the piercing loop.
  // Keep recoverable arrows/tridents; terminate expendable projectiles
  // without invoking their damage, teleport, hatch or explosion callbacks.
  if (dynamic_cast<AbstractArrow *>(&shot)) {
    shot.deflect(world, ProjectileDeflection::Reverse, nullptr, nullptr, false);
    return ProjectileDeflection::Reverse;
  }
  shot.discard();
  return ProjectileDeflection::None;
}
} // namespace tuff::plugin
