#include "redstone/world/entity/mob.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>

namespace redstone {

Slime::Slime(std::string_view typeId) : Mob(typeId) {
  entityData_.define(kDataSizeId, EntityDataSerializer::Int, 1);
}

void Slime::setSize(int newSize, bool updateHealth) {
  const int actual = std::clamp(newSize, 1, 127);
  size = actual;
  entityData_.set(kDataSizeId, actual);
  refreshDimensions();
  attributes_.setBaseValue(AttributeId::MaxHealth,
                           static_cast<double>(actual) * actual);
  attributes_.setBaseValue(AttributeId::MovementSpeed,
                           0.2 + 0.1 * static_cast<double>(actual));
  attributes_.setBaseValue(AttributeId::AttackDamage,
                           static_cast<double>(actual));
  if (updateHealth)
    setHealth(maxHealth());
}

EntityDimensions Slime::getDimensions(Pose pose) const {
  (void)pose;
  return type()
      .dimensions()
      .scale(static_cast<float>(size))
      .scale(static_cast<float>(attributes_.getValue(AttributeId::Scale)));
}

void Slime::syncDataFields() {
  Mob::syncDataFields();
  entityData_.set(kDataSizeId, size);
}

SpawnGroupData Slime::finalizeSpawn(Random &random, float specialMultiplier,
                                    SpawnGroupData groupData,
                                    EntitySpawnReason reason) {
  int sizeScale = random.nextInt(3);
  if (sizeScale < 2 && random.nextFloat() < 0.5f * specialMultiplier)
    ++sizeScale;
  setSize(1 << sizeScale, true);
  return Mob::finalizeSpawn(random, specialMultiplier, groupData, reason);
}

void Slime::addAdditionalSaveData(nbt::Tag &compound) const {
  Mob::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Size", entity_nbt::intTag(3, size - 1));
}

void Slime::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto sz = entity_nbt::integerField(compound, "Size"))
    setSize(static_cast<int>(*sz) + 1, false);
  Mob::readAdditionalSaveData(compound);
}

MagmaCube::MagmaCube(std::string_view typeId) : Slime(typeId) {}

void MagmaCube::setSize(int newSize, bool updateHealth) {
  Slime::setSize(newSize, updateHealth);
  attributes_.setBaseValue(AttributeId::Armor,
                           static_cast<double>(size) * 3.0);
}

} // namespace redstone
