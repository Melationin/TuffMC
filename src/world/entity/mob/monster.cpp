#include "redstone/world/entity/mob.hpp"
#include "redstone/world/entity/ai/goal/combat_goals.hpp"
#include "redstone/world/entity/ai/goal/common_goals.hpp"
#include "redstone/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "redstone/world/entity/ai/goal/target_goals.hpp"
#include "redstone/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <memory>

namespace redstone {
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

Monster::Monster(std::string_view typeId) : PathfinderMob(typeId) {}

float Monster::getWalkTargetValue(World &world, Pos pos) const {
  const auto brightness = world.rawBrightness(pos);
  if (!brightness.has_value())
    return 0.0f;
  return 0.5f - static_cast<float>(*brightness) / 15.0f;
}

bool Monster::shouldDropLoot(const World &world) const {
  return world.mobDropsEnabled;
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
  return id != MobEffectId::Poison;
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
                static_cast<float>(explosionRadius_) * mult, false);
  discard();
}

Drowned::Drowned(std::string_view typeId) : Zombie(typeId) {}

bool Drowned::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

} // namespace redstone
