#include "tuff/world/entity/mob/ageable_mob.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/ai/goal/animal_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/navigation/ground_path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/item/experience_orb.hpp"
#include "tuff/world/entity/vehicle/boat.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

namespace tuff {

AgeableMob::AgeableMob(std::string_view typeId) : PathfinderMob(typeId) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataAgeLockedId, EntityDataSerializer::Boolean, false);
}

void AgeableMob::setAge(int newAge) {
  const bool wasBaby = isBaby();
  age = newAge;
  const bool nowBaby = isBaby();
  entityData_.set(kDataBabyId, nowBaby);
  if (wasBaby != nowBaby) {
    refreshDimensions();
    if (!nowBaby) {
      const auto vehicle = getVehicle();
      if (const auto *boat = dynamic_cast<const AbstractBoat *>(vehicle.get());
          boat && !boat->hasEnoughSpaceFor(*this)) {
        stopRiding();
      }
    }
  }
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
  if (ageLockCooldown_ > 0)
    --ageLockCooldown_;
  if (isAlive()) {
    int currentAge = getAge();
    if (canAgeUp()) {
      setAge(currentAge + 1);
    } else if (currentAge > 0) {
      setAge(currentAge - 1);
    }
  }
}

void AgeableMob::ageUp(int seconds, bool forced) {
  if (!canAgeUp())
    return;
  const int nextAge = static_cast<int>(
      std::clamp(static_cast<std::int64_t>(getAge()) +
                     static_cast<std::int64_t>(seconds) * 20,
                 static_cast<std::int64_t>(std::numeric_limits<int>::min()),
                 std::int64_t{0}));
  // Java 26.1 adds a zero delta to ForcedAge.
  setAge(nextAge);
  if (forced) {
    if (forcedAgeTimer_ == 0) {
      forcedAgeTimer_ = 40;
    }
  }
  if (getAge() == 0) {
    setAge(forcedAge_);
  }
}

bool AgeableMob::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  const auto type = typeName();
  if (held.is(Items::GOLDEN_DANDELION) && isBaby() && ageLockCooldown_ == 0 &&
      type != "minecraft:villager" && type != "minecraft:skeleton_horse" &&
      type != "minecraft:zombie_horse") {
    setAgeLocked(!isAgeLocked());
    setAge(kBabyStartAge);
    ageLockCooldown_ = 40;
    if (isAgeLocked())
      setPersistenceRequired();
    if (!player.creative) {
      ItemStack updated = held;
      --updated.count;
      player.setItemSlot(EquipmentSlot::MainHand,
                         updated.count > 0 ? std::move(updated) : ItemStack{});
    }
    world.playSound(isAgeLocked() ? "minecraft:item.golden_dandelion.use"
                                  : "minecraft:item.golden_dandelion.unuse",
                    SoundSource::Players, position, 1.0f, 1.0f);
    return true;
  }
  return PathfinderMob::interact(world, player);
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
  entity_nbt::addTag(compound, "Age", entity_nbt::intTag(3, age));
  entity_nbt::addTag(compound, "ForcedAge", entity_nbt::intTag(3, forcedAge_));
  entity_nbt::addTag(compound, "AgeLocked",
                     entity_nbt::intTag(1, isAgeLocked()));
}

void AgeableMob::readAdditionalSaveData(const nbt::Tag &compound) {
  PathfinderMob::readAdditionalSaveData(compound);
  setAge(
      static_cast<int>(entity_nbt::integerField(compound, "Age").value_or(0)));
  forcedAge_ = static_cast<int>(
      entity_nbt::integerField(compound, "ForcedAge").value_or(0));
  setAgeLocked(entity_nbt::integerField(compound, "AgeLocked").value_or(0) !=
               0);
}

bool AgeableMob::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Age" || name == "AgeLocked" || name == "ForcedAge" ||
         PathfinderMob::isAllowedAdditionalSaveField(name);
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
  loveCause_ = player ? std::optional<EntityUuid>{player->uuid} : std::nullopt;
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
  finishBreeding(world, partner);
  world.addEntity(std::move(offspring));
}

void Animal::finishBreeding(World &world, Animal &partner) {
  // TODO: award the responsible player the breeding stat and advancement.
  setAge(6000);
  partner.setAge(6000);
  resetLove();
  partner.resetLove();
  world.broadcastEntityEvent(*this, EntityEvent::InLoveHearts);
  // Animal.finalizeSpawnChildFromBreeding creates one unsplit orb.
  if (world.rules.mobDrops)
    world.addEntity(std::make_shared<ExperienceOrb>(
        world, position, getRandom().nextInt(7) + 1));
}

void Animal::usePlayerItem(World &, ServerPlayer &player,
                           const ItemStack &held) {
  if (player.creative)
    return;
  ItemStack updated = held;
  --updated.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     updated.count > 0 ? std::move(updated) : ItemStack{});
}

bool Animal::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isFood(held)) {
    const int currentAge = getAge();
    if (currentAge == 0 && canFallInLove()) {
      usePlayerItem(world, player, held);
      setInLove(world, &player);
      return true;
    }
    if (canAgeUp()) {
      usePlayerItem(world, player, held);
      ageUp(getSpeedUpSecondsWhenFeeding(currentAge ==
                                                 std::numeric_limits<int>::min()
                                             ? std::numeric_limits<int>::max()
                                             : -currentAge),
            true);
      return true;
    }
  }
  return AgeableMob::interact(world, player);
}

bool Animal::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "InLove" || name == "LoveCause" ||
         AgeableMob::isAllowedAdditionalSaveField(name);
}

void Animal::addAdditionalSaveData(nbt::Tag &compound) const {
  AgeableMob::addAdditionalSaveData(compound);
  if (inLove_ != 0)
    entity_nbt::addTag(compound, "InLove", entity_nbt::intTag(3, inLove_));
  if (loveCause_) {
    entity_nbt::addTag(
        compound, "LoveCause",
        entity_nbt::makeIntArray({(*loveCause_)[0], (*loveCause_)[1],
                                  (*loveCause_)[2], (*loveCause_)[3]}));
  }
}

void Animal::readAdditionalSaveData(const nbt::Tag &compound) {
  inLove_ = static_cast<int>(
      entity_nbt::integerField(compound, "InLove").value_or(0));
  loveCause_.reset();
  if (const auto *cause = entity_nbt::field(compound, "LoveCause");
      cause && cause->isIntArray() && cause->asInts().size() == 4) {
    const auto &values = cause->asInts();
    loveCause_ = EntityUuid{values[0], values[1], values[2], values[3]};
  }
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

class StriderGoToLavaGoal final : public Goal {
public:
  explicit StriderGoToLavaGoal(Strider &strider) : strider_(strider) {
    setFlags(Flag::Move | Flag::Jump);
  }

  bool canUse(World &world) override {
    if (strider_.isInLava())
      return false;
    if (searchCooldown_ > 0) {
      --searchCooldown_;
      return false;
    }
    searchCooldown_ = adjustedTickDelay(200 + strider_.getRandom().nextInt(200));

    const Pos origin = strider_.blockPosition();
    std::vector<Pos> candidates;
    for (int dy = -3; dy <= 1; ++dy) {
      for (int dx = -7; dx <= 7; ++dx) {
        for (int dz = -7; dz <= 7; ++dz) {
          const Pos pos{origin.x + dx, origin.y + dy, origin.z + dz};
          if (strider_.isWithinHome(pos) && isValidTarget(world, pos))
            candidates.push_back(pos);
        }
      }
    }
    path_ = strider_.navigation().createPath(world, candidates, 0);
    if (!path_ || !path_->canReach())
      return false;
    target_ = path_->getTarget();
    return true;
  }

  bool canContinueToUse(World &world) override {
    return !strider_.isInLava() && isValidTarget(world, target_);
  }

  void start(World &world) override {
    travelTicks_ = 0;
    strider_.navigation().moveTo(world, std::move(path_), 1.0);
  }

  void stop(World &) override { strider_.navigation().stop(); }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (++travelTicks_ % 20 == 0) {
      auto path = strider_.navigation().createPath(world, target_, 0);
      if (path && path->canReach())
        strider_.navigation().moveTo(world, std::move(path), 1.0);
    }
  }

private:
  static bool isValidTarget(World &world, Pos pos) {
    if (!world.getBlock(pos).is(Blocks::LAVA))
      return false;
    const Pos abovePos = pos.relative(Direction::Up);
    const PathType above =
        WalkNodeEvaluator::getPathTypeFromState(world, abovePos);
    if (above == PathType::TRAPDOOR) {
      const BlockState state = world.getBlock(abovePos);
      return state.block().isTrapdoor() && openOf(state);
    }
    return above == PathType::OPEN || above == PathType::DOOR_OPEN ||
           above == PathType::RAIL;
  }

  Strider &strider_;
  Pos target_{};
  std::unique_ptr<Path> path_;
  int searchCooldown_ = 0;
  int travelTicks_ = 0;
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
      *this, 1.4, [this](const ItemStack &stack) {
        return !stack.empty() && stack.item() != nullptr &&
               tagBundle().hasTag(*stack.item(), ItemTag::StriderTemptItems);
      });
  temptGoal_ = tempt.get();
  goalSelector().addGoal(3, std::move(tempt));
  goalSelector().addGoal(4, std::make_unique<StriderGoToLavaGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<FollowParentGoal>(*this, 1.0));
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
  return !stack.empty() && stack.item() != nullptr &&
         tagBundle().hasTag(*stack.item(), ItemTag::StriderFood);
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
        world.hasTag(stateInside, BlockTag::StriderWarmBlocks) ||
        world.hasTag(stateOn, BlockTag::StriderWarmBlocks) ||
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
