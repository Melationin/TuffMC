#include "redstone/world/entity/mob.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

namespace redstone {

WanderingTrader::WanderingTrader(std::string_view typeId)
    : AgeableMob(typeId) {}

void WanderingTrader::tick(World &world) {
  if (despawnDelay > 0) {
    --despawnDelay;
    if (despawnDelay <= 0) {
      discard();
      return;
    }
  }
  AgeableMob::tick(world);
}

bool WanderingTrader::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return false;
}

void WanderingTrader::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableMob::addAdditionalSaveData(compound);
  if (despawnDelay != 0)
    entity_nbt::addTag(compound, "DespawnDelay",
                       entity_nbt::intTag(3, despawnDelay));
}

void WanderingTrader::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto delay = entity_nbt::integerField(compound, "DespawnDelay"))
    setDespawnDelay(static_cast<int>(*delay));
  AgeableMob::readAdditionalSaveData(compound);
}

} // namespace redstone
