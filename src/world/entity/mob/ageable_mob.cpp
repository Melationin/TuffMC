#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/ai/goal/common_goals.hpp"
#include "redstone/world/entity/player.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <memory>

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

void AgeableMob::aiStep(World &world) {
  PathfinderMob::aiStep(world);
  if (isAlive()) {
    int currentAge = getAge();
    if (currentAge < 0) {
      setAge(currentAge + 1);
    } else if (currentAge > 0) {
      setAge(currentAge - 1);
    }
  }
}

void AgeableMob::ageUp(int seconds, bool forced) {
  int nextAge = getAge() + seconds * 20;
  if (nextAge > 0) {
    nextAge = 0;
  }
  // 26.1 AgeableMob.java:117 has `int delta = age - age` (= 0), keeping
  // forcedAge at 0 so fed babies become immediately breedable at age 0.
  const int delta = 0;
  setAge(nextAge);
  if (forced) {
    forcedAge_ += delta;
    if (forcedAgeTimer_ == 0) {
      forcedAgeTimer_ = 40;
    }
  }
  if (getAge() == 0) {
    setAge(forcedAge_);
  }
}

int AgeableMob::getSpeedUpSecondsWhenFeeding(int ticksUntilAdult) {
  return static_cast<int>(static_cast<float>(ticksUntilAdult / 20) * 0.1f);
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

Animal::Animal(std::string_view typeId) : AgeableMob(typeId) {
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 16.0f);
  setPathfindingMalus(PathType::FIRE, -1.0f);
}

void Animal::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 1.5));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(7, std::make_unique<RandomLookAroundGoal>(*this));
}

bool Animal::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return false;
}

void Animal::aiStep(World &world) {
  AgeableMob::aiStep(world);
  if (getAge() != 0) {
    inLove_ = 0;
  }
  if (inLove_ > 0) {
    --inLove_;
    if (inLove_ % 10 == 0) {
      world.broadcastEntityEvent(*this, 18);
    }
  }
}

void Animal::actuallyHurt(World &world, const DamageSource &source,
                          float damage) {
  resetLove();
  AgeableMob::actuallyHurt(world, source, damage);
}

void Animal::setInLove(World &world, const ServerPlayer *player) {
  inLove_ = 600;
  if (player) {
    loveCause_ = std::dynamic_pointer_cast<ServerPlayer>(
        const_cast<ServerPlayer *>(player)->weak_from_this().lock());
  }
  world.broadcastEntityEvent(*this, 18);
}

bool Animal::canMate(const Animal &other) const {
  if (&other == this) {
    return false;
  }
  if (other.typeName() != typeName()) {
    return false;
  }
  return isAlive() && other.isAlive() && isInLove() && other.isInLove();
}

std::shared_ptr<AgeableMob>
Animal::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)world;
  (void)partner;
  return nullptr;
}

void Animal::spawnChildFromBreeding(World &world, Animal &partner) {
  std::shared_ptr<AgeableMob> offspring = getBreedOffspring(world, partner);
  if (!offspring) {
    return;
  }
  offspring->setBaby(true);
  snapToMob(*offspring, position.x, position.y, position.z, 0.0f);
  // TODO: award breeding stat/advancement & spawn ExperienceOrb.
  setAge(6000);
  partner.setAge(6000);
  resetLove();
  partner.resetLove();
  world.broadcastEntityEvent(*this, 18);
  world.addEntity(std::move(offspring));
}

bool Animal::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isFood(held)) {
    const int currentAge = getAge();
    if (currentAge == 0 && canFallInLove()) {
      if (!player.creative) {
        ItemStack updated = held;
        --updated.count;
        player.setItemSlot(EquipmentSlot::MainHand,
                           updated.count > 0 ? std::move(updated)
                                             : ItemStack{});
      }
      setInLove(world, &player);
      return true;
    }
    if (isBaby()) {
      if (!player.creative) {
        ItemStack updated = held;
        --updated.count;
        player.setItemSlot(EquipmentSlot::MainHand,
                           updated.count > 0 ? std::move(updated)
                                             : ItemStack{});
      }
      ageUp(getSpeedUpSecondsWhenFeeding(-currentAge), true);
      return true;
    }
  }
  return AgeableMob::interact(world, player);
}

bool Animal::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "InLove" || AgeableMob::isAllowedAdditionalSaveField(name);
}

void Animal::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableMob::addAdditionalSaveData(compound);
  if (inLove_ != 0)
    entity_nbt::addTag(compound, "InLove", entity_nbt::intTag(3, inLove_));
}

void Animal::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto love = entity_nbt::integerField(compound, "InLove"))
    inLove_ = static_cast<int>(*love);
  AgeableMob::readAdditionalSaveData(compound);
}

CatOcelot::CatOcelot(std::string_view typeId) : Animal(typeId) {}

bool CatOcelot::removeWhenFarAway(double distSqr) const {
  (void)distSqr;
  return !isPersistenceRequired() && tickCount > 2400;
}

Strider::Strider(std::string_view typeId) : Animal(typeId) {}

bool Strider::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

} // namespace redstone
