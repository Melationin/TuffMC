#include "world/entity/team_check.hpp"
#include "tuff/world/entity/ai/pathfinder/path.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/wave2_animals.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/navigation/wall_climber_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decoration/hanging.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "zombie_turtle_egg_goal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>

namespace tuff {

namespace mob_conversion {

bool piglinsZombifyAt(const World &world, Pos /*pos*/) {
  // TuffMC exposes PIGLINS_ZOMBIFY as a dimension attribute.
  return EnvironmentAttributes::piglinsZombify(world.dimension());
}

void copyCommonState(const Mob &from, Mob &to, bool preserveCanPickUpLoot) {
  to.setAbsorptionAmount(from.absorptionAmount());
  for (const auto &entry : from.activeEffects())
    to.addEffect(entry.second);
  to.setBaby(from.isBaby());
  if (preserveCanPickUpLoot)
    to.setCanPickUpLoot(from.canPickUpLoot());
  to.setLeftHanded(from.isLeftHanded());
  to.setNoAi(from.isNoAi());
  if (from.isPersistenceRequired())
    to.setPersistenceRequired();
  to.setCustomName(from.customName());
  to.setCustomNameVisible(from.isCustomNameVisible());
  to.setSharedFlagOnFire(from.isOnFire());
  to.setInvulnerable(from.isInvulnerable());
  to.setNoGravity(from.isNoGravity());
  to.setPortalCooldown(from.portalCooldown);
  to.setSilent(from.isSilent());
  to.commandTags = from.commandTags;
  if (from.extraNbt) {
    for (const auto name : {"Team", "CustomData"}) {
      if (const auto *tag = entity_nbt::field(*from.extraNbt, name)) {
        if (!to.extraNbt)
          to.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
        entity_nbt::addTag(*to.extraNbt, name, *tag);
      }
    }
  }
}

void copyTeam(World &world, const Mob &from, const Mob &to) {
  auto &scoreboard = world.scoreboard();
  if (const auto *team =
          scoreboard.getPlayersTeam(PlayerDataStorage::formatUuid(from.uuid))) {
    scoreboard.addPlayerToTeam(PlayerDataStorage::formatUuid(to.uuid),
                               team->name);
  }
}

void removeTeamMembership(World &world, const Mob &mob) {
  world.scoreboard().removePlayerFromTeam(PlayerDataStorage::formatUuid(mob.uuid));
}

std::shared_ptr<Mob> replace(World &world, Mob &from, std::string_view type,
                             bool preserveCanPickUpLoot) {
  auto to = createMob(world, type);
  if (!to)
    return nullptr;

  copyCommonState(from, *to, preserveCanPickUpLoot);
  for (unsigned i = 0; i < static_cast<unsigned>(EquipmentSlot::Count); ++i) {
    const auto slot = static_cast<EquipmentSlot>(i);
    const auto &item = from.getItemBySlot(slot);
    if (!item.empty()) {
      to->setItemSlot(slot, item);
      to->setDropChance(slot, from.dropChance(slot));
      from.setItemSlot(slot, ItemStack{});
    }
  }
  to->setPos(from.position);
  to->oldPosition = from.position;
  to->yaw = to->oldYaw = from.yaw;
  to->pitch = to->oldPitch = from.pitch;
  to->yBodyRot = to->yBodyRotO = from.yBodyRot;
  to->setDeltaMovement(from.deltaMovement);
  to->fallDistance = from.fallDistance;
  to->onGround = from.onGround;
  world.addEntity(to);
  copyTeam(world, from, *to);
  removeTeamMembership(world, from);
  if (auto passenger = from.getFirstPassenger()) {
    passenger->stopRiding();
    passenger->boardingCooldown = 0;
    passenger->startRiding(*to, false, false);
  }
  if (auto vehicle = from.getVehicle()) {
    from.stopRiding();
    to->startRiding(*vehicle, false, false);
  }
  if (auto holder = from.getLeashHolder()) {
    from.removeLeash(world);
    to->setLeashedTo(*holder);
  }
  from.discard();
  return to;
}

} // namespace mob_conversion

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

bool Monster::areOnSameScoreboardTeam(const World &world, const Entity &a,
                                      const Entity &b) {
  return sameScoreboardTeam(world, a, b);
}

float Monster::getWalkTargetValue(World &world, Pos pos) const {
  // Monster negates LevelReader.getPathfindingCostFromLightLevels.
  const float v = static_cast<float>(world.maxLocalRawBrightness(pos)) / 15.0f;
  const float curved = v / (4.0f - 3.0f * v);
  return 0.5f - (curved + world.dimension().ambientLight * (1.0f - curved));
}

bool Monster::shouldDropLoot(const World &world) const {
  return world.rules.mobDrops;
}

bool Monster::isInvulnerableToDamage(const DamageSource &source) const {
  DamageSource adjusted = source;
  if (const auto *player =
          dynamic_cast<const ServerPlayer *>(source.causingEntity)) {
    adjusted.isCreativePlayer |= player->creative;
  }
  return decoration::isInvulnerableToBase(*this, adjusted);
}

void Monster::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  registerCommonMonsterGoals();
}

void Monster::registerCommonMonsterGoals() {
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(
      7, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1,
                           std::make_unique<HurtByTargetGoal>(
                               *this, dynamic_cast<Zombie *>(this) != nullptr));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
}

namespace {

bool woodenDoor(World &world, Pos pos) {
  return world.hasBlockTag(world.getBlock(pos), "minecraft:wooden_doors")
      .value_or(false);
}

class ZombieBreakDoorGoal final : public Goal {
public:
  explicit ZombieBreakDoorGoal(Zombie &mob) : mob_(mob) {}
  bool requiresUpdateEveryTick() const override { return true; }
  bool canUse(World &world) override {
    auto &nav = mob_.navigation();
    if (!nav.canNavigateGround() || !mob_.horizontalCollision || nav.isDone() ||
        !world.rules.mobGriefing || world.difficulty != Difficulty::Hard)
      return false;
    const Path &path = *nav.getPath();
    const int limit =
        std::min(path.getNextNodeIndex() + 2, path.getNodeCount());
    for (int i = 0; i < limit; ++i) {
      door_ = path.getNodePos(i).relative(Direction::Up);
      if (mob_.distanceToSqr(Vec3{double(door_.x), mob_.position.y,
                                  double(door_.z)}) <= 2.25 &&
          woodenDoor(world, door_))
        return closed(world);
    }
    door_ = mob_.blockPosition().relative(Direction::Up);
    return woodenDoor(world, door_) && closed(world);
  }
  void start(World &) override { elapsed_ = 0; }
  bool canContinueToUse(World &world) override {
    return elapsed_ <= 240 && world.difficulty == Difficulty::Hard &&
           closed(world) &&
           mob_.distanceToSqr(Vec3{door_.x + .5, door_.y + .5, door_.z + .5}) <
               4.0;
  }
  void tick(World &world) override {
    if (mob_.getRandom().nextInt(20) == 0)
      world.levelEvent(1019, door_, 0);
    if (++elapsed_ == 240 && world.difficulty == Difficulty::Hard) {
      world.removeBlock(door_, false);
      world.levelEvent(1021, door_, 0);
      world.levelEvent(2001, door_, 0);
    }
  }

private:
  bool closed(World &world) const {
    return propertyValue(world.getBlock(door_), PropertyKind::Open, 0) == 0;
  }
  Zombie &mob_;
  Pos door_{};
  int elapsed_ = 0;
};

class ZombieMoveThroughVillageGoal final : public Goal {
public:
  explicit ZombieMoveThroughVillageGoal(Zombie &mob) : mob_(mob) {
    setFlags(Flag::Move);
  }
  bool canUse(World &world) override {
    auto &nav = mob_.navigation();
    const Pos start = mob_.blockPosition();
    if (!nav.canNavigateGround() ||
        (!world.dimension().hasFixedTime && world.skyDarken < 4) ||
        !world.isCloseToVillage(start, 6))
      return false;
    if (visited_.size() > 15)
      visited_.erase(visited_.begin());
    const auto find = [&](Pos pos) {
      return world.pois().findFirst({pos.x, pos.y, pos.z}, 10, kVillagePoiMask,
                                    PoiOccupancy::IsOccupied, [this](PoiPos p) {
                                      return std::find(visited_.begin(),
                                                       visited_.end(),
                                                       p) == visited_.end();
                                    });
    };
    const auto land = LandRandomPos::getPos(world, mob_, 15, 7, [&](Pos p) {
      if (world.isVillage(p)) {
        if (const auto poi = find(p))
          return -Vec3{double(poi->x - start.x), double(poi->y - start.y),
                       double(poi->z - start.z)}
                      .lengthSqr();
      }
      return -std::numeric_limits<double>::infinity();
    });
    if (!land)
      return false;
    const auto target =
        find({int(std::floor(land->x)), int(std::floor(land->y)),
              int(std::floor(land->z))});
    if (!target)
      return false;
    poi_ = *target;
    const Pos dest{poi_.x, poi_.y, poi_.z};
    nav.setCanOpenDoors(mob_.canBreakDoors());
    path_ = nav.createPath(world, dest, 0);
    nav.setCanOpenDoors(true);
    if (!path_) {
      const auto step = DefaultRandomPos::getPosTowards(
          world, mob_, 10, 7, {poi_.x + .5, double(poi_.y), poi_.z + .5},
          std::numbers::pi_v<float> / 2);
      if (!step)
        return false;
      nav.setCanOpenDoors(mob_.canBreakDoors());
      path_ = nav.createPath(world, step->x, step->y, step->z, 0);
      nav.setCanOpenDoors(true);
      if (!path_)
        return false;
    }
    for (int i = 0; i < path_->getNodeCount(); ++i) {
      const Pos node = path_->getNodePos(i);
      if (woodenDoor(world, node.relative(Direction::Up))) {
        path_ = nav.createPath(world, node, 0);
        break;
      }
    }
    return path_ != nullptr;
  }
  bool canContinueToUse(World &) override {
    return !mob_.navigation().isDone() && !near(4.0 + mob_.dimensions().width);
  }
  void start(World &world) override {
    mob_.navigation().moveTo(world, std::move(path_), 1.0);
  }
  void stop(World &) override {
    if (mob_.navigation().isDone() || near(4.0))
      visited_.push_back(poi_);
  }

private:
  bool near(double range) const {
    return mob_.distanceToSqr(Vec3{poi_.x + .5, poi_.y + .5, poi_.z + .5}) <
           range * range;
  }
  Zombie &mob_;
  PoiPos poi_{};
  std::vector<PoiPos> visited_;
  std::unique_ptr<Path> path_;
};

void rollReinforcementChance(Mob &mob, float specialMultiplier) {
  auto &chance = mob.attributes().ensure(AttributeId::SpawnReinforcements);
  auto &rng = mob.getRandom();
  chance.setBaseValue(mob.typeName() == "minecraft:zombified_piglin"
                          ? 0.0
                          : rng.nextDouble() * 0.1f);
  if (rng.nextFloat() < specialMultiplier * 0.05f) {
    if (auto *zombie = dynamic_cast<Zombie *>(&mob))
      zombie->setCanBreakDoors(true);
    chance.addOrReplacePermanentModifier({"minecraft:leader_zombie_bonus",
                                          rng.nextDouble() * 0.25 + 0.5,
                                          AttributeOp::AddValue});
  }
}

} // namespace

Zombie::Zombie(std::string_view typeId) : Monster(typeId) {
  attributes_.ensure(AttributeId::SpawnReinforcements);
  entityData_.define(kDataBabyId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataDrownedConversionId, EntityDataSerializer::Boolean,
                     false);
}

void Zombie::registerGoals() {
  // Zombie.registerGoals does not enable floating, including in deep water.
  registerCommonMonsterGoals();
  goalSelector().addGoal(4, std::make_unique<ZombieAttackTurtleEggGoal>(*this));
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
  goalSelector().addGoal(6,
                         std::make_unique<ZombieMoveThroughVillageGoal>(*this));
}

void Zombie::setCanBreakDoors(bool enabled) {
  if (!enabled && !canBreakDoors_)
    return;
  enabled = enabled && navigation().canNavigateGround();
  if (enabled == canBreakDoors())
    return;
  canBreakDoors_ = enabled;
  navigation().setCanOpenDoors(enabled);
  if (enabled) {
    auto goal = std::make_unique<ZombieBreakDoorGoal>(*this);
    goalSelector().addGoal(1, std::move(goal));
  } else {
    goalSelector().removeAllGoals([](Goal &goal) {
      return dynamic_cast<ZombieBreakDoorGoal *>(&goal) != nullptr;
    });
  }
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
  }
  if (groupData.isZombieGroup)
    setCanBreakDoors(random.nextFloat() < specialMultiplier * 0.1f);
  rollReinforcementChance(*this, specialMultiplier);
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
      if (auto *mount = dynamic_cast<Chicken *>(nearestChicken)) {
        mount->setChickenJockey(true);
        startRiding(*mount, false, false);
      }
    } else if (world.random.nextFloat() < 0.05f) {
      if (std::shared_ptr<Mob> chicken = createMob(world, "minecraft:chicken")) {
        snapToMob(*chicken, position.x, position.y, position.z, yaw);
        chicken->finalizeSpawn(world, SpawnGroupData{},
                               EntitySpawnReason::Jockey);
        static_cast<Chicken &>(*chicken).setChickenJockey(true);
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
  entity_nbt::addTag(compound, "CanBreakDoors",
                     entity_nbt::intTag(1, canBreakDoors() ? 1 : 0));
  entity_nbt::addTag(compound, "InWaterTime",
                     entity_nbt::intTag(3, isInWater() ? inWaterTime_ : -1));
  entity_nbt::addTag(compound, "DrownedConversionTime",
                     entity_nbt::intTag(3, drownedConversionTime_));
}

void Zombie::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto baby = entity_nbt::integerField(compound, "IsBaby"))
    setBaby(*baby != 0);
  Monster::readAdditionalSaveData(compound);
  setCanBreakDoors(
      entity_nbt::integerField(compound, "CanBreakDoors").value_or(0) != 0);
  inWaterTime_ = static_cast<int>(std::clamp<std::int64_t>(
      entity_nbt::integerField(compound, "InWaterTime").value_or(0), -1, 600));
  const auto conversionTime =
      entity_nbt::integerField(compound, "DrownedConversionTime").value_or(-1);
  drownedConversionTime_ = convertsInWater()
      ? static_cast<int>(std::clamp<std::int64_t>(
            conversionTime, -1, std::numeric_limits<int>::max()))
      : -1;
  entityData_.set(kDataDrownedConversionId, drownedConversionTime_ >= 0);
}

bool Zombie::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "CanBreakDoors" || name == "InWaterTime" ||
         name == "DrownedConversionTime" ||
         Monster::isAllowedAdditionalSaveField(name);
}

bool Zombie::convertsInWater() const {
  return typeName() == "minecraft:zombie" || typeName() == "minecraft:husk";
}

void Zombie::tick(World &world) {
  if (isAlive() && !isNoAi() && convertsInWater()) {
    if (drownedConversionTime_ == 0) {
      const bool husk = typeName() == "minecraft:husk";
      if (auto converted = mob_conversion::replace(
              world, *this, husk ? "minecraft:zombie" : "minecraft:drowned",
              true)) {
        const auto difficulty = world.currentDifficultyAt(blockPosition());
        rollReinforcementChance(*converted, difficulty.getSpecialMultiplier());
        if (!isSilent())
          world.levelEvent(husk ? 1041 : 1040, blockPosition());
        return;
      }
    } else if (drownedConversionTime_ > 0) {
      --drownedConversionTime_;
    } else if (!isEyeInWater()) {
      inWaterTime_ = -1;
    } else if (++inWaterTime_ >= 600) {
      drownedConversionTime_ = 300;
      entityData_.set(kDataDrownedConversionId, true);
    }
  }
  Monster::tick(world);
}

bool Zombie::hurtServer(World &world, const DamageSource &source, float amount) {
  if (!Monster::hurtServer(world, source, amount))
    return false;

  // Zombie.hurtServer calls new reinforcements independently of HurtByTargetGoal.
  auto target = getTarget();
  if (!target && source.causingEntity) {
    target = std::dynamic_pointer_cast<LivingEntity>(
        source.causingEntity->weak_from_this().lock());
  }
  auto &rng = getRandom();
  if (!target || world.difficulty != Difficulty::Hard ||
      rng.nextFloat() >= attributeValue(AttributeId::SpawnReinforcements) ||
      !world.rules.spawnMobs || !world.rules.spawnMonsters)
    return true;

  auto ally = createMob(world, typeName());
  if (!ally)
    return true;
  constexpr auto reason = EntitySpawnReason::Reinforcement;
  const Pos origin = blockPosition();
  const auto offset = [&rng]() {
    const int distance = 7 + rng.nextInt(34);
    return distance * (rng.nextInt(3) - 1);
  };
  for (int attempt = 0; attempt < 50; ++attempt) {
    const Pos pos{origin.x + offset(), origin.y + offset(), origin.z + offset()};
    if (!isSpawnPositionOk(world, pos, type()) ||
        !SpawnPlacements::instance().checkSpawnRules(type(), world, reason, pos))
      continue;

    // Vanilla uses the integer coordinates, not the centre of the block.
    ally->setPos(pos.x, pos.y, pos.z);
    bool nearby = false;
    world.forEachNonSpectatorPlayerInRadius(
        ally->position, 7.0, [&](Entity &player) {
          if (player.isAlive() && player.distanceToSqr(ally->position) < 49.0)
            nearby = true;
        });
    const Aabb box = ally->boundingBox();
    if (nearby || !ally->isSpawnUnobstructed(world) ||
        !world.noCollision(ally.get(), box) ||
        (typeName() != "minecraft:drowned" && world.containsAnyLiquid(box)))
      continue;

    ally->setTarget(target);
    ally->finalizeSpawn(world, SpawnGroupData{}, reason);
    if (!world.addEntity(ally))
      break;

    auto &caller = attributes_.ensure(AttributeId::SpawnReinforcements);
    constexpr auto chargeId = "minecraft:reinforcement_caller_charge";
    const auto previous = caller.getModifier(chargeId);
    caller.addOrReplacePermanentModifier(
        {chargeId, (previous ? previous->amount : 0.0) - 0.05,
         AttributeOp::AddValue});
    ally->attributes().ensure(AttributeId::SpawnReinforcements)
        .addPermanentModifier({"minecraft:reinforcement_callee_charge", -0.05f,
                               AttributeOp::AddValue});
    break;
  }
  return true;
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
      2,
      std::make_unique<AvoidEntityGoal>(
          *this, std::initializer_list<EntityTypeId>{EntityTypeId::Armadillo},
          6.0f, 1.0, 1.2, [](const LivingEntity &entity) {
            const auto *armadillo = dynamic_cast<const Armadillo *>(&entity);
            return armadillo && !armadillo->isScared();
          }));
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
  // Spider packs reserve negative groupSize values. Ageable and zombie
  // group data use nonnegative sizes. -1 is a spider pack without an effect.
  constexpr int kNoEffect = -1;
  constexpr int kFirstEffect = -2;
  constexpr std::array effects{MobEffectId::Speed, MobEffectId::Speed,
                               MobEffectId::Strength, MobEffectId::Regeneration,
                               MobEffectId::Invisibility};
  constexpr int kLastEffect =
      kFirstEffect - static_cast<int>(effects.size()) + 1;
  if (!result.provided) {
    result.provided = true;
    result.groupSize = kNoEffect;
    if (world.difficulty == Difficulty::Hard) {
      const float specialMultiplier =
          world.currentDifficultyAt(blockPosition()).getSpecialMultiplier();
      if (world.random.nextFloat() < 0.1f * specialMultiplier) {
        result.groupSize =
            kFirstEffect - world.random.nextInt(static_cast<int>(effects.size()));
      }
    }
  }
  if (!result.isZombieGroup && result.groupSize >= kLastEffect &&
      result.groupSize <= kFirstEffect) {
    const auto index = static_cast<std::size_t>(kFirstEffect - result.groupSize);
    addEffect(MobEffectInstance{effects[index], -1, 0});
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
  // Same priority and MOVE flag: the ocelot goal gets first refusal.
  for (const auto type : {EntityTypeId::Ocelot, EntityTypeId::Cat}) {
    goalSelector().addGoal(
        3, std::make_unique<AvoidEntityGoal>(
               *this, std::initializer_list<EntityTypeId>{type}, 6.0f, 1.0, 1.2));
  }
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
    if (swell_ == 0 && swellDir > 0) {
      if (!isSilent()) {
        world.playEntitySound("minecraft:entity.creeper.primed",
                              SoundSource::Hostile, *this, 1.0f, 0.5f);
      }
      world.gameEvent(GameEventId::PrimeFuse, position,
                      GameEventContext::of(this));
    }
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

void Creeper::onKilledEntity(World &world, LivingEntity &victim,
                             const DamageSource &source) {
  // Creeper.killedEntity: only a successful roll consumes the one-skull
  // allowance. Resolve the active table against the victim, not the killer.
  if (!isPowered() || droppedSkulls_ || !shouldDropLoot(world))
    return;
  victim.dropFromLootTable(
      world, source, false, "minecraft:charged_creeper/root",
      [&](ItemStack stack) {
        victim.spawnAtLocation(world, stack);
        droppedSkulls_ = true;
      });
}

void Creeper::explodeCreeper(World &world) {
  const float mult = isPowered() ? 2.0f : 1.0f;
  dead_ = true;
  world.explode(this, position,
                static_cast<float>(explosionRadius_) * mult, false, nullptr,
                ExplosionInteraction::Mob);
  if (!activeEffects().empty()) {
    auto cloud = std::make_shared<AreaEffectCloud>(position);
    cloud->setRadius(2.5f);
    cloud->setRadiusOnUse(-0.5f);
    cloud->setWaitTime(10);
    cloud->setDuration(300);
    cloud->setPotionDurationScale(0.25f);
    cloud->setRadiusPerTick(-cloud->radius() /
                            static_cast<float>(cloud->duration()));
    for (const auto &entry : activeEffects())
      cloud->addEffect(entry.second);
    world.addEntity(std::move(cloud));
  }
  triggerOnDeathMobEffects(world);
  discard();
}

namespace {

bool isBrightOutside(const World &world) {
  return !world.dimension().hasFixedTime && world.skyDarken < 4;
}

class DrownedNodeEvaluator final : public WalkNodeEvaluator {
public:
  Node *getStart() override {
    if (!mob_->isInWater())
      return WalkNodeEvaluator::getStart();
    const Aabb box = mob_->boundingBox();
    return getStartNode({static_cast<int>(std::floor(box.minX)),
                         static_cast<int>(std::floor(box.minY + 0.5)),
                         static_cast<int>(std::floor(box.minZ))});
  }

  Target getTarget(double x, double y, double z) override {
    return getTargetNodeAt(x, y + 0.5, z);
  }

  int getNeighbors(std::array<Node *, 32> &neighbors, Node &pos) override {
    int count = WalkNodeEvaluator::getNeighbors(neighbors, pos);
    const auto current = getCachedPathType(pos.x, pos.y, pos.z);
    const auto above = getCachedPathType(pos.x, pos.y + 1, pos.z);
    const int jumpSize = getMobPathfindingMalus(above) >= 0.0f &&
                                 current != PathType::STICKY_HONEY
                             ? static_cast<int>(std::max(1.0f, mob_->maxUpStep()))
                             : 0;
    const double height = getFloorLevel({pos.x, pos.y, pos.z});
    Node *up = findAcceptedNode(pos.x, pos.y + 1, pos.z,
                                std::max(0, jumpSize - 1), height,
                                Direction::Up, current);
    Node *down = findAcceptedNode(pos.x, pos.y - 1, pos.z, jumpSize, height,
                                  Direction::Down, current);
    if (isNeighborValid(up, pos) && up->type == PathType::WATER)
      neighbors[count++] = up;
    if (current != PathType::TRAPDOOR && isNeighborValid(down, pos) &&
        down->type == PathType::WATER)
      neighbors[count++] = down;
    return count;
  }

  PathType getPathType(PathfindingContext &context, int x, int y,
                       int z) override {
    if (context.getPathTypeFromState(x, y, z) != PathType::WATER)
      return WalkNodeEvaluator::getPathType(context, x, y, z);
    const Pos pos{x, y, z};
    for (const Pos delta : {Pos{0, -1, 0}, Pos{0, 1, 0}, Pos{-1, 0, 0},
                            Pos{1, 0, 0}, Pos{0, 0, -1}, Pos{0, 0, 1}}) {
      if (context.getPathTypeFromState(pos.x + delta.x, pos.y + delta.y,
                                       pos.z + delta.z) == PathType::BLOCKED)
        return PathType::WATER_BORDER;
    }
    return PathType::WATER;
  }

protected:
  bool isAmphibious() const noexcept override { return true; }
};

class DrownedNavigation final : public PathNavigation {
public:
  explicit DrownedNavigation(Drowned &drowned) : PathNavigation(drowned) {}
  bool canNavigateGround() const noexcept override { return true; }
  bool isStableDestination(World &world, Pos pos) const override {
    return !world.getBlock({pos.x, pos.y - 1, pos.z}).isAir();
  }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxNodes) override {
    auto evaluator = std::make_unique<DrownedNodeEvaluator>();
    nodeEvaluator_ = evaluator.get();
    return std::make_unique<PathFinder>(std::move(evaluator), maxNodes);
  }

  bool canUpdatePath() const override { return true; }
  Vec3 getTempMobPos(World &) const override {
    return mob_.position + Vec3{0.0, mob_.dimensions().height * 0.5, 0.0};
  }
  double getGroundY(World &, const Vec3 &target) const override {
    return target.y;
  }
};

class DrownedMoveControl final : public MoveControl {
public:
  explicit DrownedMoveControl(Drowned &drowned)
      : MoveControl(drowned), drowned_(drowned) {}

  void tick(World &world) override {
    if (!drowned_.wantsToSwim() || !drowned_.isInWater()) {
      if (!drowned_.onGround)
        drowned_.deltaMovement.y -= 0.008;
      MoveControl::tick(world);
      return;
    }
    const auto target = drowned_.getTarget();
    if (drowned_.isSearchingForLand() ||
        (target && target->position.y > drowned_.position.y))
      drowned_.deltaMovement.y += 0.002;
    if (!hasWanted() || drowned_.navigation().isDone()) {
      drowned_.setSpeed(0.0f);
      return;
    }

    const Vec3 delta = Vec3{wantedX_, wantedY_, wantedZ_} - drowned_.position;
    const float yaw = static_cast<float>(
        std::atan2(delta.z, delta.x) * 180.0 / std::numbers::pi - 90.0);
    drowned_.yaw = rotlerp(drowned_.yaw, yaw, 90.0f);
    drowned_.yBodyRot = drowned_.yaw;
    const float targetSpeed = static_cast<float>(
        speedModifier_ * drowned_.attributeValue(AttributeId::MovementSpeed));
    const float speed = std::lerp(drowned_.speed(), targetSpeed, 0.125f);
    drowned_.setSpeed(speed);
    drowned_.deltaMovement = drowned_.deltaMovement +
        Vec3{speed * delta.x * 0.005, speed * delta.normalize().y * 0.1,
             speed * delta.z * 0.005};
  }

private:
  Drowned &drowned_;
};

class DrownedGoToWaterGoal final : public Goal {
public:
  explicit DrownedGoToWaterGoal(Drowned &drowned) : drowned_(drowned) {
    setFlags(Flag::Move);
  }

  bool canUse(World &world) override {
    if (!isBrightOutside(world) || drowned_.isInWater())
      return false;
    const Pos origin = drowned_.blockPosition();
    for (int i = 0; i < 10; ++i) {
      const Pos pos{origin.x + world.random.nextInt(20) - 10,
                    origin.y + 2 - world.random.nextInt(8),
                    origin.z + world.random.nextInt(20) - 10};
      if (world.getBlock(pos).is(Blocks::WATER)) {
        water_ = pos;
        return true;
      }
    }
    return false;
  }

  bool canContinueToUse(World &) override {
    return !drowned_.navigation().isDone();
  }

  void start(World &world) override {
    drowned_.navigation().moveTo(world, water_.x + 0.5, water_.y,
                                 water_.z + 0.5, 1.0);
  }

private:
  Drowned &drowned_;
  Pos water_{};
};

class DrownedGoToBeachGoal final : public Goal {
public:
  explicit DrownedGoToBeachGoal(Drowned &drowned) : drowned_(drowned) {
    setFlags(Flag::Move);
  }

  bool canUse(World &world) override {
    if (isBrightOutside(world) || !drowned_.isInWater() ||
        drowned_.position.y < world.seaLevel - 3 ||
        world.gameTime() < nextSearch_)
      return false;
    nextSearch_ = world.gameTime() + 20;
    const Pos origin = drowned_.blockPosition();
    for (int dy : {-1, 0, -2, 1}) {
      for (int distance = 0; distance <= 8; ++distance) {
        for (int dx = -distance; dx <= distance; ++dx) {
          for (int dz = -distance; dz <= distance; ++dz) {
            if (std::max(std::abs(dx), std::abs(dz)) != distance)
              continue;
            const Pos feet{origin.x + dx, origin.y + dy + 1, origin.z + dz};
            const Pos support = feet.relative(Direction::Down);
            if (!world.getBlock(feet).isAir() ||
                !world.getBlock(feet.relative(Direction::Up)).isAir() ||
                !faceSturdy(world, support, world.getBlock(support),
                            Direction::Up, SupportType::Full))
              continue;
            auto path = drowned_.navigation().createPath(world, feet, 0);
            if (path && path->canReach()) {
              path_ = std::move(path);
              return true;
            }
          }
        }
      }
    }
    return false;
  }

  bool canContinueToUse(World &) override {
    return !drowned_.navigation().isDone();
  }

  void start(World &world) override {
    drowned_.setSearchingForLand(false);
    drowned_.navigation().moveTo(world, std::move(path_), 1.0);
  }

private:
  Drowned &drowned_;
  std::int64_t nextSearch_ = 0;
  std::unique_ptr<Path> path_;
};

class DrownedSwimUpGoal final : public Goal {
public:
  explicit DrownedSwimUpGoal(Drowned &drowned) : drowned_(drowned) {
    setFlags(Flag::Move);
  }

  bool canUse(World &world) override {
    return !isBrightOutside(world) && drowned_.isInWater() &&
           drowned_.position.y < world.seaLevel - 2;
  }
  bool canContinueToUse(World &world) override {
    return !stuck_ && canUse(world);
  }
  void start(World &) override {
    drowned_.setSearchingForLand(true);
    stuck_ = false;
  }
  void stop(World &) override { drowned_.setSearchingForLand(false); }

  void tick(World &world) override {
    auto &nav = drowned_.navigation();
    const auto destination = nav.getTargetPos();
    if (!nav.isDone() && destination &&
        (Vec3{destination->x + 0.5, destination->y + 0.5,
              destination->z + 0.5} - drowned_.position).lengthSqr() >= 4.0)
      return;
    const auto next = DefaultRandomPos::getPosTowards(
        world, drowned_, 4, 8,
        {drowned_.position.x, static_cast<double>(world.seaLevel - 1),
         drowned_.position.z},
        std::numbers::pi / 2.0);
    stuck_ = !next || !nav.moveTo(world, next->x, next->y, next->z, 1.0);
  }

private:
  Drowned &drowned_;
  bool stuck_ = false;
};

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

Drowned::Drowned(std::string_view typeId) : Zombie(typeId) {
  setPathfindingMalus(PathType::WATER, 0.0f);
  setPathfindingMalus(PathType::WALKABLE, 6.0f);
  setPathfindingMalus(PathType::WATER_BORDER, 4.0f);
}

bool Drowned::checkSpawnObstruction(World &world) const {
  return isSpawnUnobstructed(world);
}

std::unique_ptr<PathNavigation> Drowned::createNavigation() {
  return std::make_unique<DrownedNavigation>(*this);
}

std::unique_ptr<MoveControl> Drowned::createMoveControl() {
  return std::make_unique<DrownedMoveControl>(*this);
}

bool Drowned::okTarget(const World &world, const LivingEntity *target) const {
  if (!target)
    return false;
  return !isBrightOutside(world) || target->isInWater();
}

bool Drowned::wantsToSwim() const {
  auto target = getTarget();
  return searchingForLand_ || (target && target->isInWater());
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
  trident->setPickupItemStack(tridentItem);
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

SpawnGroupData Drowned::finalizeSpawn(Random &random, float specialMultiplier,
                                      SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  auto result = Zombie::finalizeSpawn(random, specialMultiplier, groupData, reason);
  if (reason != EntitySpawnReason::Conversion &&
      getItemBySlot(EquipmentSlot::MainHand).empty() &&
      random.nextFloat() > 0.9) {
    const int roll = random.nextInt(16);
    if (roll < 10) {
      setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::TRIDENT, 1));
    } else {
      setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::FISHING_ROD, 1));
    }
  }
  if (getItemBySlot(EquipmentSlot::OffHand).empty() &&
      random.nextFloat() < 0.03f) {
    setItemSlot(EquipmentSlot::OffHand, ItemStack(Items::NAUTILUS_SHELL, 1));
    setGuaranteedDrop(EquipmentSlot::OffHand);
  }
  return result;
}

SpawnGroupData Drowned::finalizeSpawn(World &world, SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  // Mob's World overload dispatches the Random overload above for equipment.
  auto result = Zombie::finalizeSpawn(world, groupData, reason);
  if ((reason == EntitySpawnReason::Natural ||
       reason == EntitySpawnReason::Structure) &&
      getItemBySlot(EquipmentSlot::MainHand).is(Items::TRIDENT) &&
      world.random.nextFloat() < 0.5f && !isBaby() &&
      !world.hasTag(world.getBiome(blockPosition()),
                    BiomeTag::MoreFrequentDrownedSpawns)) {
    if (auto mount = createMob(world, "minecraft:zombie_nautilus")) {
      if (reason == EntitySpawnReason::Structure)
        mount->setPersistenceRequired();
      snapToMob(*mount, position.x, position.y, position.z, yaw);
      mount->finalizeSpawn(world, SpawnGroupData{}, reason);
      startRiding(*mount, false, false);
      world.addEntity(mount);
    }
  }
  return result;
}

void Drowned::registerGoals() {
  goalSelector().addGoal(4, std::make_unique<ZombieAttackTurtleEggGoal>(*this));
  goalSelector().addGoal(1, std::make_unique<DrownedGoToWaterGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<DrownedTridentAttackGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<DrownedAttackGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<DrownedGoToBeachGoal>(*this));
  goalSelector().addGoal(6, std::make_unique<DrownedSwimUpGoal>(*this));
  goalSelector().addGoal(7, std::make_unique<RandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this, true));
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
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this, true));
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
  if (isInvulnerableToDamage(source))
    return false;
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
