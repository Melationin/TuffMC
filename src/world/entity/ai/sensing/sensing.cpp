#include "redstone/world/entity/ai/sensing/sensing.hpp"
#include "redstone/world/entity/mob.hpp"
#include "redstone/world/level/engine.hpp"

namespace redstone {

Sensing::Sensing(Mob &mob) : mob_(mob) {}

void Sensing::tick() {
  seen_.clear();
  unseen_.clear();
}

bool Sensing::hasLineOfSight(World &world, const Entity &target) {
  const int targetId = target.id;
  if (seen_.contains(targetId))
    return true;
  if (unseen_.contains(targetId))
    return false;

  // 源码对照 `LivingEntity.hasLineOfSight`（LivingEntity.java:3257-3274）：
  const bool los = mob_.hasLineOfSight(world, target);

  if (los) {
    seen_.insert(targetId);
  } else {
    unseen_.insert(targetId);
  }
  return los;
}

} // namespace redstone
