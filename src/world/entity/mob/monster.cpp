#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "tuff/world/entity/ai/navigation/water_bound_path_navigation.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

namespace tuff {
namespace {

class SpiderAttackGoal final : public MeleeAttackGoal {
public:
  explicit SpiderAttackGoal(Spider &spider)
      : MeleeAttackGoal(spider, 1.0, true) {}

  bool canUse(World &world) override {
    return MeleeAttackGoal::canUse(world) && !mob_.isVehicle();
  }

  bool canContinueToUse(World &world) override {
    const float br = mob_.getLightLevelDependentMagicValue(world);
    if (br >= 0.5f && world.random.nextInt(100) == 0) {
      mob_.setTarget(nullptr);
      return false;
    }
    return MeleeAttackGoal::canContinueToUse(world);
  }
};

class SpiderTargetGoal final : public NearestAttackableTargetGoal {
public:
  SpiderTargetGoal(Spider &spider, TargetClass targetClass,
                   TargetingConditions::Selector selector = {})
      : NearestAttackableTargetGoal(spider, targetClass, kDefaultRandomInterval,
                                    true, false, std::move(selector)) {}

  bool canUse(World &world) override {
    if (mob_.getLightLevelDependentMagicValue(world) >= 0.5f) {
      return false;
    }
    return NearestAttackableTargetGoal::canUse(world);
  }
};

} // namespace

Monster::Monster(std::string_view typeId) : PathfinderMob(typeId) {
  xpReward_ = 5;
}

float Monster::getWalkTargetValue(World &world, Pos pos) const {
  const auto brightness = world.rawBrightness(pos);
  if (!brightness.has_value())
    return 0.0f;
  return 0.5f - static_cast<float>(*brightness) / 15.0f;
}

bool Monster::shouldDropLoot(const World &world) const {
  return world.rules.mobDrops;
}

void Monster::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(
      7, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
}

Zombie::Zombie(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
}

void Zombie::registerGoals() {
  Monster::registerGoals();
  // 对齐 26.1 `Zombie.addBehaviourGoals()`（`Zombie.java:125-127`）：
  // 主动攻击村民/流浪商人（mustSee=false）、铁傀儡（mustSee=true）与陆地幼体海龟。
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, false,
             false, [](const LivingEntity &e, World &) {
               return dynamic_cast<const AbstractVillager *>(&e) != nullptr;
             }));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               return e.typeName() == "minecraft:iron_golem";
             }));
  targetSelector().addGoal(
      5, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               const auto *mob = dynamic_cast<const Mob *>(&e);
               return e.typeName() == "minecraft:turtle" && mob != nullptr &&
                      mob->isBaby() && !e.isInWater();
             }));
  // TODO: BreakDoorGoal (when canBreakDoors), ZombieAttackTurtleEggGoal, MoveThroughVillageGoal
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

int Zombie::getBaseExperienceReward(World &world) const {
  const int base =
      isBaby() ? static_cast<int>(static_cast<double>(xpReward_) * 2.5)
               : xpReward_;
  return computeBaseExperienceReward(world, base);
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

bool Zombie::isSunSensitive() const {
  return typeName() != "minecraft:husk" &&
         typeName() != "minecraft:zombified_piglin";
}

void Zombie::aiStep(World &world) {
  Monster::aiStep(world);
  if (isAlive() && isSunSensitive()) {
    burnUndeadIfSunBurn(world);
  }
}

Spider::Spider(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte, std::int8_t{0});
}

void Spider::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      2, std::make_unique<AvoidEntityGoal>(
             *this,
             [](const LivingEntity &e) {
               return e.typeName() == "minecraft:armadillo";
             },
             6.0f, 1.0, 1.2));
  goalSelector().addGoal(3, std::make_unique<LeapAtTargetGoal>(*this, 0.4f));
  goalSelector().addGoal(4, std::make_unique<SpiderAttackGoal>(*this));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.8));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(6, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<SpiderTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player));
  targetSelector().addGoal(
      3, std::make_unique<SpiderTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living,
             [](const LivingEntity &e, World &) {
               return e.typeName() == "minecraft:iron_golem";
             }));
}

std::unique_ptr<PathNavigation> Spider::createNavigation() {
  return std::make_unique<WallClimberNavigation>(*this);
}

bool Spider::isClimbing() const {
  return (entityData_.get<std::int8_t>(kDataFlagsId) & 1) != 0;
}

void Spider::setClimbing(bool value) {
  auto flags = entityData_.get<std::int8_t>(kDataFlagsId);
  flags = value ? static_cast<std::int8_t>(flags | 1)
                : static_cast<std::int8_t>(flags & ~1);
  entityData_.set(kDataFlagsId, flags);
}

bool Spider::onClimbable(World &world) {
  (void)world;
  return isClimbing();
}

bool Spider::canBeAffected(MobEffectId id) const {
  return id == MobEffectId::Poison ? false : Monster::canBeAffected(id);
}

void Spider::syncDataFields() { Monster::syncDataFields(); }

void Spider::tick(World &world) {
  Monster::tick(world);
  setClimbing(horizontalCollision);
}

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

CaveSpider::CaveSpider(std::string_view typeId) : Spider(typeId) {}

bool CaveSpider::doHurtTarget(World &world, Entity &target) {
  if (!Spider::doHurtTarget(world, target))
    return false;
  if (auto *living = dynamic_cast<LivingEntity *>(&target)) {
    int poisonSeconds = 0;
    if (world.difficulty == Difficulty::Normal) {
      poisonSeconds = 7;
    } else if (world.difficulty == Difficulty::Hard) {
      poisonSeconds = 15;
    }
    if (poisonSeconds > 0) {
      living->addEffect(MobEffectInstance{MobEffectId::Poison,
                                          poisonSeconds * 20, 0},
                        this);
    }
  }
  return true;
}

SpawnGroupData CaveSpider::finalizeSpawn(World &world, SpawnGroupData groupData,
                                         EntitySpawnReason reason) {
  return Monster::finalizeSpawn(world, groupData, reason);
}

Creeper::Creeper(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataSwellDirId, EntityDataSerializer::Int, -1);
  entityData_.define(kDataIsPoweredId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataIsIgnitedId, EntityDataSerializer::Boolean, false);
}

void Creeper::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<SwellGoal>(*this));
  goalSelector().addGoal(
      3, std::make_unique<AvoidEntityGoal>(
             *this,
             [](const LivingEntity &e) {
               return e.typeName() == "minecraft:ocelot" ||
                      e.typeName() == "minecraft:cat";
             },
             6.0f, 1.0, 1.2));
  goalSelector().addGoal(4, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.8));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(6, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(
      1, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
  targetSelector().addGoal(2, std::make_unique<HurtByTargetGoal>(*this));
}

void Creeper::tick(World &world) {
  if (isAlive()) {
    oldSwell_ = swell_;
    if (isIgnited()) {
      setSwellDir(1);
    }
    const int swellDir = getSwellDir();
    swell_ += swellDir;
    if (swell_ < 0) {
      swell_ = 0;
    }
    if (swell_ >= maxSwell_) {
      swell_ = maxSwell_;
      explodeCreeper(world);
    }
  }
  Monster::tick(world);
}

int Creeper::getMaxFallDistance() const {
  return getTarget() == nullptr ? getComfortableFallDistance(0.0f)
                                : getComfortableFallDistance(health() - 1.0f);
}

bool Creeper::causeFallDamage(World &world, double distance,
                              float damageMultiplier, DamageKind kind) {
  const bool damaged =
      Monster::causeFallDamage(world, distance, damageMultiplier, kind);
  swell_ += static_cast<int>(distance * 1.5);
  if (swell_ > maxSwell_ - 5) {
    swell_ = maxSwell_ - 5;
  }
  return damaged;
}

void Creeper::setTarget(std::shared_ptr<LivingEntity> target) {
  if (target && target->typeName() == "minecraft:goat") {
    return;
  }
  Monster::setTarget(std::move(target));
}

bool Creeper::doHurtTarget(World &world, Entity &target) {
  (void)world;
  (void)target;
  return true;
}

void Creeper::syncDataFields() { Monster::syncDataFields(); }

bool Creeper::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "powered" || name == "Fuse" || name == "ExplosionRadius" ||
         name == "ignited";
}

void Creeper::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Monster::addAdditionalSaveData(compound);
  addTag(compound, "powered", intTag(1, isPowered() ? 1 : 0));
  addTag(compound, "Fuse",
         intTag(2, std::clamp(maxSwell_, -32768, 32767)));
  addTag(compound, "ExplosionRadius",
         intTag(1, std::clamp(explosionRadius_, -128, 127)));
  addTag(compound, "ignited", intTag(1, isIgnited() ? 1 : 0));
}

void Creeper::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto p = integerField(compound, "powered"))
    setPowered(*p != 0);
  if (auto f = integerField(compound, "Fuse"))
    maxSwell_ = static_cast<int>(*f);
  if (auto r = integerField(compound, "ExplosionRadius"))
    explosionRadius_ = static_cast<int>(*r);
  if (auto ig = integerField(compound, "ignited")) {
    if (*ig != 0)
      ignite();
    else
      entityData_.set(kDataIsIgnitedId, false);
  }
  Monster::readAdditionalSaveData(compound);
}

void Creeper::explodeCreeper(World &world) {
  const float mult = isPowered() ? 2.0f : 1.0f;
  world.explode(this, position,
                static_cast<float>(explosionRadius_) * mult, false, nullptr,
                ExplosionInteraction::Mob);
  discard();
}

namespace {

class DrownedTridentAttackGoal final : public RangedAttackGoal {
public:
  explicit DrownedTridentAttackGoal(Drowned &drowned)
      : RangedAttackGoal(drowned, drowned, 1.0, 40, 10.0f), drowned_(drowned) {}

  bool canUse(World &world) override {
    return RangedAttackGoal::canUse(world) &&
           drowned_.getItemBySlot(EquipmentSlot::MainHand).is(Items::TRIDENT);
  }

  void start(World &world) override {
    RangedAttackGoal::start(world);
    drowned_.setAggressive(true);
  }

  void stop(World &world) override {
    RangedAttackGoal::stop(world);
    drowned_.setAggressive(false);
  }

private:
  Drowned &drowned_;
};

class DrownedAttackGoal final : public MeleeAttackGoal {
public:
  explicit DrownedAttackGoal(Drowned &drowned)
      : MeleeAttackGoal(drowned, 1.0, false), drowned_(drowned) {}

  bool canUse(World &world) override {
    return MeleeAttackGoal::canUse(world) &&
           drowned_.okTarget(world, drowned_.getTarget().get()) &&
           !drowned_.getItemBySlot(EquipmentSlot::MainHand).is(Items::TRIDENT);
  }

  bool canContinueToUse(World &world) override {
    return MeleeAttackGoal::canContinueToUse(world) &&
           drowned_.okTarget(world, drowned_.getTarget().get());
  }

private:
  Drowned &drowned_;
};

} // namespace

Drowned::Drowned(std::string_view typeId) : Zombie(typeId) {}

bool Drowned::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

std::unique_ptr<PathNavigation> Drowned::createNavigation() {
  return std::make_unique<WaterBoundPathNavigation>(*this, false);
}

bool Drowned::okTarget(const World &world, const LivingEntity *target) const {
  if (!target)
    return false;
  return world.skyDarken >= 4 || target->isInWater();
}

bool Drowned::wantsToSwim() const {
  auto target = getTarget();
  return target != nullptr && target->isInWater();
}

void Drowned::updateSwimming() {
  setSwimming(isEffectiveAi() && isUnderWater() && wantsToSwim());
}

void Drowned::aiStep(World &world) {
  Zombie::aiStep(world);
  updateSwimming();
}

void Drowned::travel(World &world, Vec3 input) {
  if (isEffectiveAi() && isUnderWater() && wantsToSwim()) {
    moveRelative(0.01f, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.9;
  } else {
    Zombie::travel(world, input);
  }
}

void Drowned::performRangedAttack(World &world, LivingEntity &target, float) {
  ItemStack mainHand = getItemBySlot(EquipmentSlot::MainHand);
  ItemStack tridentItem =
      mainHand.is(Items::TRIDENT) ? mainHand : ItemStack(Items::TRIDENT, 1);
  auto trident = std::make_shared<ThrownTrident>();
  trident->setOwner(this);
  trident->setFiredFromWeapon(tridentItem);
  trident->setPos(position.x, position.y + eyeHeight() - 0.1, position.z);
  trident->oldPosition = trident->position;
  const double xd = target.position.x - position.x;
  const double yd =
      (target.position.y + target.dimensions().height / 3.0) -
      trident->position.y;
  const double zd = target.position.z - position.z;
  const double dist = std::sqrt(xd * xd + zd * zd);
  const float inaccuracy =
      std::max(0.0f, 14.0f - static_cast<float>(world.difficulty) * 4.0f);
  trident->shoot(world, xd, yd + dist * 0.2, zd, 1.6f, inaccuracy);
  world.addEntity(std::move(trident));
  world.playSound("minecraft:entity.drowned.shoot", SoundSource::Hostile,
                  position, 1.0f,
                  1.0f / (world.random.nextFloat() * 0.4f + 0.8f));
}

SpawnGroupData Drowned::finalizeSpawn(World &world, SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  SpawnGroupData result = Zombie::finalizeSpawn(world, groupData, reason);
  if (getItemBySlot(EquipmentSlot::MainHand).empty() &&
      world.random.nextFloat() > 0.9f) {
    const int roll = world.random.nextInt(16);
    if (roll < 10) {
      setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::TRIDENT, 1));
    } else {
      setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::FISHING_ROD, 1));
    }
  }
  return result;
}

void Drowned::registerGoals() {
  goalSelector().addGoal(2, std::make_unique<DrownedTridentAttackGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<DrownedAttackGoal>(*this));
  goalSelector().addGoal(7, std::make_unique<RandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, 10, true,
             false, [this](const LivingEntity &e, World &w) {
               return okTarget(w, &e);
             }));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               return e.typeName() == "minecraft:villager" ||
                      e.typeName() == "minecraft:wandering_trader" ||
                      e.typeName() == "minecraft:iron_golem" ||
                      e.typeName() == "minecraft:axolotl";
             }));
  targetSelector().addGoal(
      5, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               const auto *mob = dynamic_cast<const Mob *>(&e);
               return e.typeName() == "minecraft:turtle" && mob != nullptr &&
                      mob->isBaby() && !e.isInWater();
             }));
}

// ===========================================================================
// Silverfish & Giant
// ===========================================================================

namespace {

int nextSymmetricOffset(int cur) noexcept {
  return cur <= 0 ? (1 - cur) : -cur;
}

} // namespace

class SilverfishWakeUpFriendsGoal final : public Goal {
public:
  explicit SilverfishWakeUpFriendsGoal(Silverfish &silverfish)
      : silverfish_(silverfish) {}

  bool canUse(World &) override { return silverfish_.lookForFriends_ > 0; }

  void tick(World &world) override {
    --silverfish_.lookForFriends_;
    if (silverfish_.lookForFriends_ > 0)
      return;

    const Pos basePos = silverfish_.blockPosition();
    for (int yOff = 0; yOff <= 5 && yOff >= -5;
         yOff = nextSymmetricOffset(yOff)) {
      for (int xOff = 0; xOff <= 10 && xOff >= -10;
           xOff = nextSymmetricOffset(xOff)) {
        for (int zOff = 0; zOff <= 10 && zOff >= -10;
             zOff = nextSymmetricOffset(zOff)) {
          const Pos testPos{basePos.x + xOff, basePos.y + yOff,
                            basePos.z + zOff};
          const BlockState state = world.getBlock(testPos);
          const auto host = Silverfish::hostStateByInfested(state);
          if (!host.has_value())
            continue;
          if (world.rules.mobGriefing) {
            world.removeBlock(testPos, false);
            auto friendFish = std::make_shared<Silverfish>();
            friendFish->setPos(testPos.x + 0.5, static_cast<double>(testPos.y),
                               testPos.z + 0.5);
            world.addEntity(std::move(friendFish));
          } else {
            world.setBlock(testPos, *host, 3);
          }
          if (world.random.nextInt(2) == 0)
            return;
        }
      }
    }
  }

private:
  Silverfish &silverfish_;
};

class SilverfishMergeWithStoneGoal final : public RandomStrollGoal {
public:
  explicit SilverfishMergeWithStoneGoal(Silverfish &silverfish)
      : RandomStrollGoal(silverfish, 1.0, 10) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (mob_.getTarget() != nullptr || !mob_.navigation().isDone())
      return false;
    if (world.rules.mobGriefing && world.random.nextInt(10) == 0) {
      static constexpr std::array<Direction, 6> kDirs{
          Direction::Down,  Direction::Up,   Direction::North,
          Direction::South, Direction::West, Direction::East};
      selectedDir_ = kDirs[static_cast<std::size_t>(world.random.nextInt(6))];
      const Pos base{static_cast<int>(std::floor(mob_.position.x)),
                     static_cast<int>(std::floor(mob_.position.y + 0.5)),
                     static_cast<int>(std::floor(mob_.position.z))};
      const Pos targetPos = base.relative(selectedDir_);
      if (Silverfish::isCompatibleHostBlock(world.getBlock(targetPos))) {
        doMerge_ = true;
        return true;
      }
    }
    doMerge_ = false;
    return RandomStrollGoal::canUse(world);
  }

  bool canContinueToUse(World &world) override {
    return doMerge_ ? false : RandomStrollGoal::canContinueToUse(world);
  }

  void start(World &world) override {
    if (!doMerge_) {
      RandomStrollGoal::start(world);
      return;
    }
    const Pos base{static_cast<int>(std::floor(mob_.position.x)),
                   static_cast<int>(std::floor(mob_.position.y + 0.5)),
                   static_cast<int>(std::floor(mob_.position.z))};
    const Pos targetPos = base.relative(selectedDir_);
    if (const auto infested =
            Silverfish::infestedStateByHost(world.getBlock(targetPos))) {
      world.setBlock(targetPos, *infested, 3);
      mob_.spawnAnim(world);
      mob_.discard();
    }
  }

private:
  Direction selectedDir_ = Direction::North;
  bool doMerge_ = false;
};

Silverfish::Silverfish(std::string_view typeId) : Monster(typeId) {}

std::optional<BlockState>
Silverfish::infestedStateByHost(const BlockState &host) {
  if (host.is(Blocks::STONE))
    return Blocks::INFESTED_STONE.defaultState();
  if (host.is(Blocks::COBBLESTONE))
    return Blocks::INFESTED_COBBLESTONE.defaultState();
  if (host.is(Blocks::STONE_BRICKS))
    return Blocks::INFESTED_STONE_BRICKS.defaultState();
  if (host.is(Blocks::MOSSY_STONE_BRICKS))
    return Blocks::INFESTED_MOSSY_STONE_BRICKS.defaultState();
  if (host.is(Blocks::CRACKED_STONE_BRICKS))
    return Blocks::INFESTED_CRACKED_STONE_BRICKS.defaultState();
  if (host.is(Blocks::CHISELED_STONE_BRICKS))
    return Blocks::INFESTED_CHISELED_STONE_BRICKS.defaultState();
  if (host.is(Blocks::DEEPSLATE)) {
    return Blocks::INFESTED_DEEPSLATE.defaultState().with(
        "axis", host.getView("axis", "y"));
  }
  return std::nullopt;
}

std::optional<BlockState>
Silverfish::hostStateByInfested(const BlockState &infested) {
  if (infested.is(Blocks::INFESTED_STONE))
    return Blocks::STONE.defaultState();
  if (infested.is(Blocks::INFESTED_COBBLESTONE))
    return Blocks::COBBLESTONE.defaultState();
  if (infested.is(Blocks::INFESTED_STONE_BRICKS))
    return Blocks::STONE_BRICKS.defaultState();
  if (infested.is(Blocks::INFESTED_MOSSY_STONE_BRICKS))
    return Blocks::MOSSY_STONE_BRICKS.defaultState();
  if (infested.is(Blocks::INFESTED_CRACKED_STONE_BRICKS))
    return Blocks::CRACKED_STONE_BRICKS.defaultState();
  if (infested.is(Blocks::INFESTED_CHISELED_STONE_BRICKS))
    return Blocks::CHISELED_STONE_BRICKS.defaultState();
  if (infested.is(Blocks::INFESTED_DEEPSLATE)) {
    return Blocks::DEEPSLATE.defaultState().with(
        "axis", infested.getView("axis", "y"));
  }
  return std::nullopt;
}

bool Silverfish::isCompatibleHostBlock(const BlockState &state) {
  return infestedStateByHost(state).has_value();
}

bool Silverfish::isInfestedBlock(const BlockState &state) {
  return hostStateByInfested(state).has_value();
}

void Silverfish::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(3,
                         std::make_unique<SilverfishWakeUpFriendsGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(5,
                         std::make_unique<SilverfishMergeWithStoneGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
}

float Silverfish::getWalkTargetValue(World &world, Pos pos) const {
  if (isCompatibleHostBlock(world.getBlock(pos.relative(Direction::Down))))
    return 10.0f;
  return Monster::getWalkTargetValue(world, pos);
}

void Silverfish::tick(World &world) {
  yBodyRot = yaw;
  Monster::tick(world);
}

void Silverfish::notifyHurtForFriends() {
  if (lookForFriends_ == 0)
    lookForFriends_ = Goal::adjustedTickDelay(20);
}

bool Silverfish::hurtServer(World &world, const DamageSource &source,
                            float damage) {
  if (source.causingEntity != nullptr || source.kind == DamageKind::Magic) {
    notifyHurtForFriends();
  }
  return Monster::hurtServer(world, source, damage);
}

Giant::Giant(std::string_view typeId) : Monster(typeId) {}

float Giant::getWalkTargetValue(World &world, Pos pos) const {
  return Monster::getWalkTargetValue(world, pos);
}

} // namespace tuff
