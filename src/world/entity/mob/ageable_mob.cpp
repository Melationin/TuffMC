#include "tuff/world/entity/mob.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <limits>
#include <memory>

namespace tuff {

AgeableMob::AgeableMob(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataAgeLockedId, EntityDataSerializer::Boolean, false);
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

int Animal::getBaseExperienceReward(World &world) const {
  return 1 + world.random.nextInt(3);
}

void Animal::aiStep(World &world) {
  AgeableMob::aiStep(world);
  if (getAge() != 0) {
    inLove_ = 0;
  }
  if (inLove_ > 0) {
    --inLove_;
    if (inLove_ % 10 == 0) {
      world.broadcastEntityEvent(*this, EntityEvent::InLoveHearts);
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
  world.broadcastEntityEvent(*this, EntityEvent::InLoveHearts);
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
  world.broadcastEntityEvent(*this, EntityEvent::InLoveHearts);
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

namespace {

class StriderPathNavigation final : public GroundPathNavigation {
public:
  explicit StriderPathNavigation(Strider &mob) : GroundPathNavigation(mob) {}

  bool isStableDestination(World &world, Pos pos) const override {
    return world.getBlock(pos).is(Blocks::LAVA) ||
           GroundPathNavigation::isStableDestination(world, pos);
  }
};

} // namespace

Strider::Strider(std::string_view typeId) : Animal(typeId) {
  blocksBuilding = true;
  entityData_.define(kDataBoostTime, EntityDataSerializer::Int, 0);
  entityData_.define(kDataSuffocating, EntityDataSerializer::Boolean, false);
  setPathfindingMalus(PathType::WATER, -1.0f);
  setPathfindingMalus(PathType::LAVA, 0.0f);
  setPathfindingMalus(PathType::FIRE_IN_NEIGHBOR, 0.0f);
  setPathfindingMalus(PathType::FIRE, 0.0f);
}

std::unique_ptr<PathNavigation> Strider::createNavigation() {
  return std::make_unique<StriderPathNavigation>(*this);
}

void Strider::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<PanicGoal>(*this, 1.65));
  goalSelector().addGoal(2, std::make_unique<BreedGoal>(*this, 1.0));
  auto tempt = std::make_unique<TemptGoal>(
      *this, 1.4, [](const ItemStack &stack) {
        return itemHasTag(stack.id(), "minecraft:strider_tempt_items")
                   .value_or(false) ||
               stack.is(Items::WARPED_FUNGUS) ||
               stack.is(Items::WARPED_FUNGUS_ON_A_STICK);
      });
  temptGoal_ = tempt.get();
  goalSelector().addGoal(3, std::move(tempt));
  goalSelector().addGoal(4, std::make_unique<FollowParentGoal>(*this, 1.1));
  goalSelector().addGoal(7, std::make_unique<RandomStrollGoal>(*this, 1.0, 60));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(9, std::make_unique<RandomLookAroundGoal>(*this));
}

bool Strider::canStandOnFluid(const FluidState &fluid) const {
  return !fluid.isEmpty() && fluidHasTag(fluid.getType(), FluidTag::Lava);
}

float Strider::getWalkTargetValue(World &world, Pos pos) const {
  const FluidState fs = fluidStateOf(world.getBlock(pos));
  if (!fs.isEmpty() && fluidHasTag(fs.getType(), FluidTag::Lava)) {
    return 10.0f;
  }
  return isInLava() ? -std::numeric_limits<float>::infinity() : 0.0f;
}

bool Strider::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

bool Strider::isSuffocating() const {
  return entityData_.get<bool>(kDataSuffocating);
}

void Strider::setSuffocating(bool suffocating) {
  entityData_.set(kDataSuffocating, suffocating);
  AttributeInstance &speed = attributes_.ensure(AttributeId::MovementSpeed);
  if (suffocating) {
    if (!speed.hasModifier(kSuffocatingModifierId)) {
      speed.addTransientModifier(AttributeModifier{
          std::string(kSuffocatingModifierId), -0.34,
          AttributeOp::AddMultipliedBase, false});
      refreshDirtyAttributes();
    }
  } else if (speed.hasModifier(kSuffocatingModifierId)) {
    speed.removeModifier(kSuffocatingModifierId);
    refreshDirtyAttributes();
  }
}

int Strider::boostTime() const { return entityData_.get<int>(kDataBoostTime); }

void Strider::setBoostTime(int ticks) {
  entityData_.set(kDataBoostTime, ticks);
}

bool Strider::isFood(const ItemStack &stack) const {
  return itemHasTag(stack.id(), "minecraft:strider_food").value_or(false) ||
         stack.is(Items::WARPED_FUNGUS);
}

std::shared_ptr<AgeableMob>
Strider::getBreedOffspring(World &world, const AgeableMob &partner) {
  (void)world;
  (void)partner;
  return std::make_shared<Strider>();
}

void Strider::checkFallDamage(World &world, double ya, bool onGroundNow) {
  if (isInLava()) {
    resetFallDistance();
  } else {
    Animal::checkFallDamage(world, ya, onGroundNow);
  }
}

void Strider::travel(World &world, Vec3 input) {
  const FluidState fs = fluidStateOf(world.getBlock(blockPosition()));
  if ((isInWater() || isInLava()) && !canStandOnFluid(fs)) {
    travelInFluid(world, input);
  } else {
    travelInAir(world, input);
  }
}

void Strider::floatStrider(World &world) {
  if (!isInLava()) {
    return;
  }
  const Pos bp = blockPosition();
  const double lavaHalfTop = static_cast<double>(bp.y) + 0.5;
  const FluidState aboveFluid =
      fluidStateOf(world.getBlock(bp.relative(Direction::Up)));
  const bool aboveIsLava =
      !aboveFluid.isEmpty() && fluidHasTag(aboveFluid.getType(), FluidTag::Lava);
  if (position.y >= lavaHalfTop - 1.0e-5 && !aboveIsLava) {
    onGround = true;
    if (deltaMovement.y < 0.0) {
      deltaMovement.y = 0.0;
    }
    if (position.y < lavaHalfTop) {
      setPos(position.x, lavaHalfTop, position.z);
    }
  } else {
    deltaMovement = deltaMovement * 0.5 + Vec3{0.0, 0.05, 0.0};
    ++motionRevision;
  }
}

void Strider::tick(World &world) {
  if (!isNoAi()) {
    const BlockState stateInside = world.getBlock(blockPosition());
    const BlockState stateOn = world.getBlock(getOnPosLegacy(world));
    const bool inWarmBlocks =
        blockHasTag(stateInside, "minecraft:strider_warm_blocks")
            .value_or(false) ||
        blockHasTag(stateOn, "minecraft:strider_warm_blocks").value_or(false) ||
        fluidHeight(world, true) > 0.0;
    bool onWarmStrider = false;
    if (const auto vehicle = getVehicle()) {
      if (const auto *strider = dynamic_cast<const Strider *>(vehicle.get())) {
        onWarmStrider = !strider->isSuffocating();
      }
    }
    setSuffocating(!inWarmBlocks && !onWarmStrider);
  }
  Animal::tick(world);
  floatStrider(world);
}

void Strider::syncDataFields() { Animal::syncDataFields(); }

} // namespace tuff
