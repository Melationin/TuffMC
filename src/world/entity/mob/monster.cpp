#include "redstone/world/entity/mob.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

namespace redstone {

Monster::Monster(std::string_view typeId) : PathfinderMob(typeId) {}

Zombie::Zombie(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
}

void Zombie::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  if (wasBaby != nowBaby)
    refreshDimensions();
  entityData_.set(kDataBabyId, nowBaby);
}

EntityDimensions Zombie::getDimensions(Pose pose) const {
  return isBaby() ? resolveBabyDimensions() : Monster::getDimensions(pose);
}

void Zombie::syncDataFields() {
  Monster::syncDataFields();
  entityData_.set(kDataBabyId, isBaby());
}

SpawnGroupData Zombie::finalizeSpawn(Random &random, float specialMultiplier,
                                     SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  groupData =
      Monster::finalizeSpawn(random, specialMultiplier, groupData, reason);
  if (reason != EntitySpawnReason::Conversion)
    setCanPickUpLoot(random.nextFloat() < 0.55f * specialMultiplier);
  if (!groupData.provided) {
    groupData.provided = true;
    groupData.isZombieGroup = true;
    groupData.isBaby = random.nextFloat() < 0.05f;
    groupData.canSpawnJockey = true;
  }
  if (groupData.isZombieGroup && groupData.isBaby) {
    setBaby(true);
    // canBreakDoors 的字段尚未建模（无寻路），TODO(S-5)；保持随机消耗与源码一致。
    (void)(random.nextFloat() < specialMultiplier * 0.1f);
    // TODO(S-5): Zombie.populateDefaultEquipmentSlots / Enchantments
  }
  return groupData;
}

SpawnGroupData Zombie::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  SpawnGroupData result = Monster::finalizeSpawn(world, groupData, reason);
  if (result.isBaby && result.canSpawnJockey) {
    // 0.25% 鸡骑士 = 5%（幼体）* 5%（骑士）；原版先尝试骑附近未被骑乘的鸡，
    // 否则新建一只鸡。
    if (world.random.nextFloat() < 0.05f) {
      Entity *nearestChicken = nullptr;
      const Aabb search = boundingBox().inflate(5.0, 3.0, 5.0);
      for (Entity *candidate : world.entitiesIn(search)) {
        if (!candidate || candidate->isRemoved() ||
            candidate->typeName() != "minecraft:chicken")
          continue;
        if (candidate->isVehicle())
          continue;
        nearestChicken = candidate;
        break;
      }
      if (nearestChicken != nullptr)
        startRiding(*nearestChicken, false, false);
    } else if (world.random.nextFloat() < 0.05f) {
      if (std::shared_ptr<Mob> chicken = createMob(world, "minecraft:chicken")) {
        snapToMob(*chicken, position.x, position.y, position.z, yaw);
        chicken->finalizeSpawn(world, SpawnGroupData{},
                               EntitySpawnReason::Jockey);
        world.addEntity(chicken);
        startRiding(*chicken, false, false);
      }
    }
  }
  return result;
}

void Zombie::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsBaby",
                     entity_nbt::intTag(1, isBaby() ? 1 : 0));
}

void Zombie::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto baby = entity_nbt::integerField(compound, "IsBaby"))
    setBaby(*baby != 0);
  Monster::readAdditionalSaveData(compound);
}

Spider::Spider(std::string_view typeId) : Monster(typeId) {}

SpawnGroupData Spider::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  SpawnGroupData result = Monster::finalizeSpawn(world, groupData, reason);
  // 1% 骷髅骑士：skeleton.startRiding(spider)。
  if (world.random.nextInt(100) == 0) {
    if (std::shared_ptr<Mob> skeleton = createMob(world, "minecraft:skeleton")) {
      snapToMob(*skeleton, position.x, position.y, position.z, yaw);
      skeleton->finalizeSpawn(world, SpawnGroupData{},
                              EntitySpawnReason::Jockey);
      world.addEntity(skeleton);
      skeleton->startRiding(*this, false, false);
    }
  }
  return result;
}

Piglin::Piglin(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataPiglinImmuneId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataPiglinBabyId, EntityDataSerializer::Boolean, false);
}

void Piglin::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  if (wasBaby != nowBaby)
    refreshDimensions();
  entityData_.set(kDataPiglinBabyId, nowBaby);
}

EntityDimensions Piglin::getDimensions(Pose pose) const {
  return isBaby() ? resolveBabyDimensions() : Monster::getDimensions(pose);
}

void Piglin::syncDataFields() {
  Monster::syncDataFields();
  entityData_.set(kDataPiglinBabyId, isBaby());
}

void Piglin::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "IsBaby",
                     entity_nbt::intTag(1, isBaby() ? 1 : 0));
}

void Piglin::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto baby = entity_nbt::integerField(compound, "IsBaby"))
    setBaby(*baby != 0);
  Monster::readAdditionalSaveData(compound);
}

} // namespace redstone
