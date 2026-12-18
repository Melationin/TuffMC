#include "tuff/world/entity/mob/water_animal.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

namespace tuff {

namespace {

void tickAquaticAir(LivingEntity &mob, World &world, int preTickAirSupply) {
  if (mob.isAlive() && !mob.isInWater()) {
    if (preTickAirSupply <= -19) {
      mob.setAirSupply(0);
      mob.hurtServer(world, DamageSource::fromKind(DamageKind::Drown), 2.0f);
    } else {
      mob.setAirSupply(preTickAirSupply - 1);
    }
  } else {
    mob.setAirSupply(mob.maxAirSupply());
  }
}

} // namespace

ItemStack makeAquaticMobBucket(const Mob &mob, ItemStack bucket,
                               nbt::Tag data) {
  using namespace entity_nbt;
  addTag(data, "Health", nbt::Tag::makeFloat(mob.health()));
  if (mob.isNoAi())
    addTag(data, "NoAI", intTag(1, 1));
  if (mob.isSilent())
    addTag(data, "Silent", intTag(1, 1));
  if (mob.isNoGravity())
    addTag(data, "NoGravity", intTag(1, 1));
  if (mob.hasGlowingTag())
    addTag(data, "Glowing", intTag(1, 1));
  if (mob.isInvulnerable())
    addTag(data, "Invulnerable", intTag(1, 1));
  ItemComponentData components =
      bucket.components ? *bucket.components : ItemComponentData{};
  if (const auto &name = mob.customName())
    components.setCustomName(*name);
  else
    components.clear(ComponentId::CustomName);
  components.setExtra(ComponentId::BucketEntityData, std::move(data));
  return withItemComponents(std::move(bucket), std::move(components));
}

void giveAquaticMobBucket(World &world, ServerPlayer &player,
                          ItemStack filled) {
  if (!player.creative) {
    ItemStack held = player.getItemBySlot(EquipmentSlot::MainHand);
    if (--held.count <= 0) {
      player.setItemSlot(EquipmentSlot::MainHand, std::move(filled));
      return;
    }
    player.setItemSlot(EquipmentSlot::MainHand, std::move(held));
  }
  if (!player.onItemPickup || player.onItemPickup(filled) == 0)
    world.spawnItemAt(player.position, filled);
}

WaterAnimal::WaterAnimal(std::string_view typeId) : PathfinderMob(typeId) {}

void WaterAnimal::tick(World &world) {
  const int preTickAirSupply = airSupply();
  PathfinderMob::tick(world);
  if (!isRemoved())
    handleAirSupply(world, preTickAirSupply);
}

void WaterAnimal::handleAirSupply(World &world, int preTickAirSupply) {
  tickAquaticAir(*this, world, preTickAirSupply);
}

bool WaterAnimal::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

int WaterAnimal::getBaseExperienceReward(World &world) const {
  return 1 + world.random.nextInt(3);
}

AgeableWaterCreature::AgeableWaterCreature(std::string_view typeId)
    : AgeableMob(typeId) {}

void AgeableWaterCreature::tick(World &world) {
  const int preTickAirSupply = airSupply();
  AgeableMob::tick(world);
  if (!isRemoved())
    handleAirSupply(world, preTickAirSupply);
}

void AgeableWaterCreature::handleAirSupply(World &world, int preTickAirSupply) {
  tickAquaticAir(*this, world, preTickAirSupply);
}

bool AgeableWaterCreature::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

int AgeableWaterCreature::getBaseExperienceReward(World &world) const {
  return 1 + world.random.nextInt(3);
}

} // namespace tuff
