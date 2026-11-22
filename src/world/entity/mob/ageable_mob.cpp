#include "redstone/world/entity/mob.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

namespace redstone {

AgeableMob::AgeableMob(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
}

void AgeableMob::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  if (wasBaby != nowBaby)
    refreshDimensions();
  entityData_.set(kDataBabyId, nowBaby);
}

EntityDimensions AgeableMob::getDimensions(Pose pose) const {
  return isBaby() ? resolveBabyDimensions()
                  : PathfinderMob::getDimensions(pose);
}

void AgeableMob::syncDataFields() {
  PathfinderMob::syncDataFields();
  entityData_.set(kDataBabyId, isBaby());
}

SpawnGroupData AgeableMob::finalizeSpawn(Random &random,
                                         float specialMultiplier,
                                         SpawnGroupData groupData,
                                         EntitySpawnReason reason) {
  if (!groupData.provided)
    groupData = defaultAgeableGroupData();
  if (groupData.shouldSpawnBaby && groupData.groupSize > 0 &&
      random.nextFloat() <= groupData.babySpawnChance) {
    setAge(kBabyStartAge);
  }
  groupData.increaseGroupSizeByOne();
  return PathfinderMob::finalizeSpawn(random, specialMultiplier, groupData,
                                      reason);
}

void AgeableMob::addAdditionalSaveData(nbt::Tag &compound) const {
  PathfinderMob::addAdditionalSaveData(compound);
  if (age != 0)
    entity_nbt::addTag(compound, "Age", entity_nbt::intTag(3, age));
}

void AgeableMob::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto ag = entity_nbt::integerField(compound, "Age"))
    setAge(static_cast<int>(*ag));
  PathfinderMob::readAdditionalSaveData(compound);
}

Animal::Animal(std::string_view typeId) : AgeableMob(typeId) {}

bool Animal::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return false;
}

CatOcelot::CatOcelot(std::string_view typeId) : Animal(typeId) {}

bool CatOcelot::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return !isPersistenceRequired() && tickCount > 2400;
}

} // namespace redstone
