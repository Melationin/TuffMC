#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "world/entity/block_clip.hpp"
#include "universal_anger_goal.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_tags.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/thrown_potion.hpp"
#include "tuff/world/fluid/fluid.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>

namespace tuff {
namespace {

constexpr std::string_view kEndermanAttackingModifierId = "minecraft:attacking";

class SkeletonMeleeAttackGoal final : public MeleeAttackGoal {
public:
  explicit SkeletonMeleeAttackGoal(AbstractSkeleton &skeleton)
      : MeleeAttackGoal(skeleton, 1.2, false) {}

  void start(World &world) override {
    MeleeAttackGoal::start(world);
    mob_.setAggressive(true);
  }

  void stop(World &world) override {
    MeleeAttackGoal::stop(world);
    mob_.setAggressive(false);
  }
};

bool isWaterBlockState(const BlockState &state) {
  if (waterloggedOf(state))
    return true;
  const FluidState fluid = fluidStateOf(state);
  return !fluid.isEmpty() && fluidHasTag(fluid.getType(), FluidTag::Water);
}

bool randomTeleportEntity(Mob &mob, World &world, double xx, double yy,
                          double zz) {
  const Vec3 prev = mob.position;
  double y = yy;
  bool ok = false;
  Pos pos{static_cast<int>(std::floor(xx)), static_cast<int>(std::floor(yy)),
          static_cast<int>(std::floor(zz))};
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action teleport(world, &mob, TP_TELEPORT);
  if (teleport) {
    teleport.text = "enderman";
    teleport.pos = pos;
    teleport.destination = {xx, yy, zz};
  }
#endif
  if (world.isChunkLoaded(pos.x >> 4, pos.z >> 4)) {
    bool landed = false;
    while (!landed && pos.y > world.minY()) {
      const Pos below{pos.x, pos.y - 1, pos.z};
      if (blocksMotion(world.getBlock(below))) {
        landed = true;
      } else {
        y -= 1.0;
        pos = below;
      }
    }
    if (landed) {
#ifdef TUFF_PLUGIN_LOADER
      // Authorize the descended target before even a temporary setPos.
      if (teleport) {
        teleport.pos = pos;
        teleport.destination = {xx, y, zz};
        if (!teleport.allow())
          return false;
      }
#endif
      mob.setPos(xx, y, zz);
      if (world.noCollision(&mob, mob.boundingBox()) &&
          !world.containsAnyLiquid(mob.boundingBox())) {
        ok = true;
      }
    }
  }
  if (!ok) {
    mob.setPos(prev);
#ifdef TUFF_PLUGIN_LOADER
    teleport.finish(false);
#endif
    return false;
  }
  mob.resetFallDistance();
  mob.navigation().stop();
  world.synchronizeEntityAfterMove(mob, prev);
  world.gameEvent(GameEventId::Teleport, prev, GameEventContext::of(&mob));
  world.broadcastEntityEvent(mob, EntityEvent::Teleport);
#ifdef TUFF_PLUGIN_LOADER
  teleport.finish(true);
#endif
  return true;
}

class EndermanFreezeWhenLookedAt final : public Goal {
public:
  explicit EndermanFreezeWhenLookedAt(Enderman &enderman)
      : enderman_(enderman) {
    setFlags(Goal::Flag::Jump | Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    const auto target = enderman_.getTarget();
    target_ = target;
    const auto *player = dynamic_cast<const ServerPlayer *>(target.get());
    if (!player)
      return false;
    if (player->distanceToSqr(enderman_) > 256.0)
      return false;
    return enderman_.isLookingAtMe(world, *player);
  }

  void start(World &world) override {
    (void)world;
    enderman_.navigation().stop();
  }

  void tick(World &world) override {
    (void)world;
    if (const auto target = target_.lock()) {
      enderman_.lookControl().setLookAt(
          target->position.x, target->eyePosition().y, target->position.z);
    }
  }

private:
  Enderman &enderman_;
  std::weak_ptr<LivingEntity> target_;
};

class EndermanLookForPlayerGoal final : public NearestAttackableTargetGoal {
public:
  explicit EndermanLookForPlayerGoal(Enderman &enderman)
      : NearestAttackableTargetGoal(enderman, TargetClass::Player, 10, false,
                                    false),
        enderman_(enderman) {
    const auto angerInducing = [this](const LivingEntity &target,
                                      World &world) {
      const auto *player = dynamic_cast<const ServerPlayer *>(&target);
      if (!player)
        return false;
      const bool staredOrAngry =
          enderman_.isLookingAtMe(world, *player) ||
          enderman_.angerState().isAngryAt(*player, world);
      return staredOrAngry && !enderman_.hasIndirectPassenger(*player);
    };
    startAggroConditions_ =
        TargetingConditions::forCombat().setSelector(angerInducing);
    continueAggroConditions_ =
        TargetingConditions::forCombat().ignoreLineOfSight();
  }

  bool canUse(World &world) override {
    startAggroConditions_.setRange(getFollowDistance());
    std::shared_ptr<LivingEntity> best;
    double bestDistSqr = std::numeric_limits<double>::max();
    const double range = getFollowDistance();
    world.forEachNonSpectatorPlayerInRadius(
        enderman_.position, range, [&](Entity &e) {
          auto *sp = dynamic_cast<ServerPlayer *>(&e);
          if (!sp || sp->isRemoved() || sp->creative || sp->spectator)
            return;
          if (!startAggroConditions_.test(world, &enderman_, *sp))
            return;
          const double dSqr = enderman_.distanceToSqr(*sp);
          if (dSqr < bestDistSqr) {
            if (auto shared = std::dynamic_pointer_cast<LivingEntity>(
                    sp->weak_from_this().lock())) {
              bestDistSqr = dSqr;
              best = std::move(shared);
            }
          }
        });
    pendingTarget_ = best;
    return best != nullptr;
  }

  void start(World &world) override {
    (void)world;
    aggroTime_ = adjustedTickDelay(5);
    teleportTime_ = 0;
    enderman_.setBeingStaredAt();
  }

  void stop(World &world) override {
    pendingTarget_.reset();
    NearestAttackableTargetGoal::stop(world);
  }

  bool canContinueToUse(World &world) override {
    if (const auto pending = pendingTarget_.lock()) {
      if (!startAggroConditions_.selector(*pending, world))
        return false;
      enderman_.lookAt(*pending, 10.0f, 10.0f);
      return true;
    }
    if (const auto target = target_.lock()) {
      if (enderman_.hasIndirectPassenger(*target))
        return false;
      if (continueAggroConditions_.test(world, &enderman_, *target))
        return true;
    }
    return NearestAttackableTargetGoal::canContinueToUse(world);
  }

  void tick(World &world) override {
    if (enderman_.getTarget() == nullptr) {
      targetMob_.reset();
    }
    if (const auto pending = pendingTarget_.lock()) {
      if (--aggroTime_ <= 0) {
        target_ = pending;
        pendingTarget_.reset();
        NearestAttackableTargetGoal::start(world);
      }
      return;
    }
    if (const auto target = target_.lock()) {
      if (!enderman_.isPassenger()) {
        const auto *player = dynamic_cast<const ServerPlayer *>(target.get());
        if (player && enderman_.isLookingAtMe(world, *player)) {
          if (player->distanceToSqr(enderman_) < 16.0) {
            enderman_.teleport(world);
          }
          teleportTime_ = 0;
        } else if (target->distanceToSqr(enderman_) > 256.0 &&
                   teleportTime_++ >= adjustedTickDelay(30) &&
                   enderman_.teleportTowards(world, *target)) {
          teleportTime_ = 0;
        }
      }
    }
    NearestAttackableTargetGoal::tick(world);
  }

private:
  Enderman &enderman_;
  std::weak_ptr<LivingEntity> pendingTarget_;
  int aggroTime_ = 0;
  int teleportTime_ = 0;
  TargetingConditions startAggroConditions_;
  TargetingConditions continueAggroConditions_;
};

class EndermanLeaveBlockGoal final : public Goal {
public:
  explicit EndermanLeaveBlockGoal(Enderman &enderman) : enderman_(enderman) {}

  bool canUse(World &world) override {
    if (!enderman_.getCarriedBlock().has_value())
      return false;
    if (!world.rules.mobGriefing)
      return false;
    const int chance = reducedTickDelay(2000);
    return chance <= 0 || world.random.nextInt(chance) == 0;
  }

  void tick(World &world) override {
    const auto carried = enderman_.getCarriedBlock();
    if (!carried.has_value())
      return;
    const int xt = static_cast<int>(
        std::floor(enderman_.position.x - 1.0 + world.random.nextDouble() * 2.0));
    const int yt = static_cast<int>(
        std::floor(enderman_.position.y + world.random.nextDouble() * 2.0));
    const int zt = static_cast<int>(
        std::floor(enderman_.position.z - 1.0 + world.random.nextDouble() * 2.0));
    const Pos pos{xt, yt, zt};
    const Pos below{xt, yt - 1, zt};
    const BlockState targetState = world.getBlock(pos);
    const BlockState belowState = world.getBlock(below);
    const BlockState updated =
        world.updateFromNeighbourShapes(pos, *carried);
    if (targetState.isAir() && !belowState.isAir() &&
        !belowState.is(Blocks::BEDROCK) &&
        isCollisionShapeFullBlock(world, below, belowState) &&
        updated.block().canSurvive(world, pos, updated)) {
      const Aabb unitBox{static_cast<double>(pos.x),
                         static_cast<double>(pos.y),
                         static_cast<double>(pos.z),
                         static_cast<double>(pos.x + 1),
                         static_cast<double>(pos.y + 1),
                         static_cast<double>(pos.z + 1)};
      bool hasOtherEntity = false;
      for (const Entity *e : world.entitiesIn(unitBox)) {
        if (e && e != &enderman_ && !e->isRemoved()) {
          hasOtherEntity = true;
          break;
        }
      }
      if (!hasOtherEntity && world.setBlock(pos, updated, 3)) {
        world.gameEvent(GameEventId::BlockPlace, pos,
                        GameEventContext::of(&enderman_, updated));
        enderman_.setCarriedBlock(std::nullopt);
      }
    }
  }

private:
  Enderman &enderman_;
};

class EndermanTakeBlockGoal final : public Goal {
public:
  explicit EndermanTakeBlockGoal(Enderman &enderman) : enderman_(enderman) {}

  bool canUse(World &world) override {
    if (enderman_.getCarriedBlock().has_value())
      return false;
    if (!world.rules.mobGriefing)
      return false;
    const int chance = reducedTickDelay(20);
    return chance <= 0 || world.random.nextInt(chance) == 0;
  }

  void tick(World &world) override {
    const int xt = static_cast<int>(
        std::floor(enderman_.position.x - 2.0 + world.random.nextDouble() * 4.0));
    const int yt = static_cast<int>(
        std::floor(enderman_.position.y + world.random.nextDouble() * 3.0));
    const int zt = static_cast<int>(
        std::floor(enderman_.position.z - 2.0 + world.random.nextDouble() * 4.0));
    const Pos pos{xt, yt, zt};
    const BlockState state = world.getBlock(pos);
    const bool holdable = world.hasTag(state, BlockTag::EndermanHoldable);
    if (!holdable)
      return;
    const Pos mobPos = enderman_.blockPosition();
    const Vec3 from{static_cast<double>(mobPos.x) + 0.5,
                    static_cast<double>(yt) + 0.5,
                    static_cast<double>(mobPos.z) + 0.5};
    const Vec3 to{static_cast<double>(xt) + 0.5,
                  static_cast<double>(yt) + 0.5,
                  static_cast<double>(zt) + 0.5};
    const BlockHitResult hit = clipBlockOutline(world, from, to);
    const bool reachable = hit.pos == pos;
    if (reachable && world.removeBlock(pos, false)) {
      world.gameEvent(GameEventId::BlockDestroy, pos,
                      GameEventContext::of(&enderman_, state));
      enderman_.setCarriedBlock(state.block().defaultState());
    }
  }

private:
  Enderman &enderman_;
};

} // namespace

// ===========================================================================
// AbstractSkeleton / Skeleton / Stray / Bogged / Parched
// ===========================================================================

AbstractSkeleton::AbstractSkeleton(std::string_view typeId) : Monster(typeId) {}

void AbstractSkeleton::registerGoals() {
  goalSelector().addGoal(2, std::make_unique<RestrictSunGoal>(*this));
  goalSelector().addGoal(3, std::make_unique<FleeSunGoal>(*this, 1.0));
  goalSelector().addGoal(
      3, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Wolf},
             6.0f, 1.0, 1.2));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(6, std::make_unique<RandomLookAroundGoal>(*this));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               return e.typeName() == "minecraft:iron_golem";
             }));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               if (e.typeName() != "minecraft:turtle")
                 return false;
               const auto *mob = dynamic_cast<const Mob *>(&e);
               return mob != nullptr && mob->isBaby() && !e.isInWater();
             }));
  reassessWeaponGoal(nullptr);
}

void AbstractSkeleton::reassessWeaponGoal(World *world) {
  if (!isAiInitialized())
    return;
  if (meleeGoal_) {
    if (world)
      goalSelector().removeGoal(meleeGoal_, *world);
    else
      goalSelector().removeGoal(meleeGoal_);
    meleeGoal_ = nullptr;
  }
  if (bowGoal_) {
    if (world)
      goalSelector().removeGoal(bowGoal_, *world);
    else
      goalSelector().removeGoal(bowGoal_);
    bowGoal_ = nullptr;
  }
  if (getItemBySlot(EquipmentSlot::MainHand).is(Items::BOW) ||
      getItemBySlot(EquipmentSlot::OffHand).is(Items::BOW)) {
    const Difficulty diff = world ? world->difficulty : cachedDifficulty();
    const int interval = diff == Difficulty::Hard ? getHardAttackInterval()
                                                  : getAttackInterval();
    auto goal = std::make_unique<RangedBowAttackGoal>(*this, *this, 1.0,
                                                      interval, 15.0f);
    bowGoal_ = goal.get();
    goalSelector().addGoal(4, std::move(goal));
  } else {
    auto goal = std::make_unique<SkeletonMeleeAttackGoal>(*this);
    meleeGoal_ = goal.get();
    goalSelector().addGoal(4, std::move(goal));
  }
}

void AbstractSkeleton::setItemSlot(EquipmentSlot slot, ItemStack stack) {
  Monster::setItemSlot(slot, std::move(stack));
  if ((slot == EquipmentSlot::MainHand || slot == EquipmentSlot::OffHand) &&
      isAiInitialized()) {
    reassessWeaponGoal(lastWorldPtr());
  }
}

void AbstractSkeleton::populateDefaultEquipmentSlots(Random &random,
                                                     float specialMultiplier) {
  (void)random;
  (void)specialMultiplier;
  setItemSlot(EquipmentSlot::MainHand, itemStack("minecraft:bow", 1));
}

SpawnGroupData AbstractSkeleton::finalizeSpawn(Random &random,
                                               float specialMultiplier,
                                               SpawnGroupData groupData,
                                               EntitySpawnReason reason) {
  groupData =
      Monster::finalizeSpawn(random, specialMultiplier, groupData, reason);
  populateDefaultEquipmentSlots(random, specialMultiplier);
  setCanPickUpLoot(random.nextFloat() < 0.55f * specialMultiplier);
  reassessWeaponGoal(nullptr);
  return groupData;
}

SpawnGroupData AbstractSkeleton::finalizeSpawn(World &world,
                                               SpawnGroupData groupData,
                                               EntitySpawnReason reason) {
  SpawnGroupData result = Monster::finalizeSpawn(world, groupData, reason);
  reassessWeaponGoal(&world);
  return result;
}

void AbstractSkeleton::aiStep(World &world) {
  Monster::aiStep(world);
  if (isAlive() && isSunSensitive()) {
    burnUndeadIfSunBurn(world);
  }
}

void AbstractSkeleton::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  reassessWeaponGoal(nullptr);
}

std::shared_ptr<Arrow> AbstractSkeleton::getArrow(World &world,
                                                  float distanceFactor) {
  auto arrow = std::make_shared<Arrow>();
  arrow->setOwner(this);
  arrow->setPos(position.x, eyePosition().y - 0.1, position.z);
  const double diffBonus = static_cast<double>(world.difficulty) * 0.11;
  const double noise =
      (world.random.nextDouble() - world.random.nextDouble()) * 0.57425;
  arrow->setBaseDamage(static_cast<double>(distanceFactor) * 2.0 + diffBonus +
                       noise);
  return arrow;
}

void AbstractSkeleton::performRangedAttack(World &world, LivingEntity &target,
                                           float distanceFactor) {
  auto arrow = getArrow(world, distanceFactor);
  if (!arrow)
    return;
  const double xd = target.position.x - position.x;
  const double yd = target.position.y +
                    static_cast<double>(target.dimensions().height) / 3.0 -
                    arrow->position.y;
  const double zd = target.position.z - position.z;
  const double horiz = std::sqrt(xd * xd + zd * zd);
  const float inaccuracy =
      static_cast<float>(14 - static_cast<int>(world.difficulty) * 4);
  arrow->shoot(world, xd, yd + horiz * 0.2, zd, 1.6f, inaccuracy);
  world.addEntity(std::move(arrow));
}

Skeleton::Skeleton(std::string_view typeId) : AbstractSkeleton(typeId) {
  entityData_.define(kDataStrayConversionId, EntityDataSerializer::Boolean,
                     false);
}

bool Skeleton::isFreezeConverting() const {
  return entityData_.get<bool>(kDataStrayConversionId);
}

void Skeleton::setFreezeConverting(bool converting) {
  entityData_.set(kDataStrayConversionId, converting);
}

void Skeleton::syncDataFields() {
  AbstractSkeleton::syncDataFields();
  entityData_.set(kDataStrayConversionId, isFreezeConverting());
}

void Skeleton::tick(World &world) {
  if (isAlive() && !isNoAi()) {
    if (isInPowderSnow) {
      if (isFreezeConverting()) {
        if (conversionTime_ <= 0) {
          if (mob_conversion::replace(world, *this, "minecraft:stray", true)) {
            if (!isSilent())
              world.levelEvent(1048, blockPosition());
            return;
          }
        } else {
          --conversionTime_;
        }
      } else if (++inPowderSnowTime_ >= 140) {
        conversionTime_ = 300;
        setFreezeConverting(true);
      }
    } else {
      inPowderSnowTime_ = -1;
      setFreezeConverting(false);
    }
  }
  AbstractSkeleton::tick(world);
}

bool Skeleton::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "StrayConversionTime" ||
         AbstractSkeleton::isAllowedAdditionalSaveField(name);
}

void Skeleton::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractSkeleton::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "StrayConversionTime",
                     entity_nbt::intTag(3, isFreezeConverting() ? conversionTime_
                                                                : -1));
}

void Skeleton::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto conv = entity_nbt::integerField(compound, "StrayConversionTime")) {
    if (*conv != -1) {
      conversionTime_ = static_cast<int>(*conv);
      setFreezeConverting(true);
    } else {
      conversionTime_ = -1;
      setFreezeConverting(false);
    }
  }
  AbstractSkeleton::readAdditionalSaveData(compound);
}

Stray::Stray(std::string_view typeId) : AbstractSkeleton(typeId) {}

std::shared_ptr<Arrow> Stray::getArrow(World &world, float distanceFactor) {
  auto arrow = AbstractSkeleton::getArrow(world, distanceFactor);
  if (arrow) {
    arrow->addEffect(MobEffectInstance{MobEffectId::Slowness, 600, 0});
  }
  return arrow;
}

Bogged::Bogged(std::string_view typeId) : AbstractSkeleton(typeId) {
  entityData_.define(kDataShearedId, EntityDataSerializer::Boolean, false);
}

bool Bogged::isSheared() const {
  return entityData_.get<bool>(kDataShearedId);
}

void Bogged::setSheared(bool sheared) {
  entityData_.set(kDataShearedId, sheared);
}

void Bogged::shear(World &world, SoundSource source, const ItemStack &tool) {
  world.playSound("minecraft:entity.bogged.shear", source, position, 1.0f,
                  1.0f);
  dropFromShearingLootTable(
      world, "minecraft:shearing/bogged", tool, [&](ItemStack drop) {
        world.spawnItemAt(position + Vec3{0.0, dimensions().height, 0.0}, drop);
      });
  setSheared(true);
}

bool Bogged::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::SHEARS) && readyForShearing()) {
    shear(world, SoundSource::Players, held);
    world.gameEvent(GameEventId::Shear, position,
                    GameEventContext::of(&player));
    ItemStack updated = held;
    if (updated.hurtAndBreak(1, player.creative, &world.random)) {
      player.broadcastBreakEvent(world, EquipmentSlot::MainHand);
    }
    player.setItemSlot(EquipmentSlot::MainHand, std::move(updated));
    return true;
  }
  return AbstractSkeleton::interact(world, player);
}

void Bogged::syncDataFields() {
  AbstractSkeleton::syncDataFields();
  entityData_.set(kDataShearedId, isSheared());
}

bool Bogged::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "sheared" ||
         AbstractSkeleton::isAllowedAdditionalSaveField(name);
}

void Bogged::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractSkeleton::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "sheared",
                     entity_nbt::intTag(1, isSheared() ? 1 : 0));
}

void Bogged::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto s = entity_nbt::integerField(compound, "sheared"))
    setSheared(*s != 0);
  AbstractSkeleton::readAdditionalSaveData(compound);
}

std::shared_ptr<Arrow> Bogged::getArrow(World &world, float distanceFactor) {
  auto arrow = AbstractSkeleton::getArrow(world, distanceFactor);
  if (arrow) {
    arrow->addEffect(MobEffectInstance{MobEffectId::Poison, 100, 0});
  }
  return arrow;
}

Parched::Parched(std::string_view typeId) : AbstractSkeleton(typeId) {}

std::shared_ptr<Arrow> Parched::getArrow(World &world, float distanceFactor) {
  auto arrow = AbstractSkeleton::getArrow(world, distanceFactor);
  if (arrow) {
    arrow->addEffect(MobEffectInstance{MobEffectId::Weakness, 600, 0});
  }
  return arrow;
}

// ===========================================================================
// Enderman
// ===========================================================================

Enderman::Enderman(std::string_view typeId) : Monster(typeId) {
  entityData_.define(kDataCarryStateId,
                     EntityDataSerializer::OptionalBlockState,
                     std::optional<BlockState>{});
  entityData_.define(kDataCreepyId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataStaredAtId, EntityDataSerializer::Boolean, false);
  setPathfindingMalus(PathType::WATER, -1.0f);
}

void Enderman::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(1,
                         std::make_unique<EndermanFreezeWhenLookedAt>(*this));
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(
      7, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0, 0.0f));
  goalSelector().addGoal(8, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));
  goalSelector().addGoal(10, std::make_unique<EndermanLeaveBlockGoal>(*this));
  goalSelector().addGoal(11, std::make_unique<EndermanTakeBlockGoal>(*this));
  targetSelector().addGoal(1,
                           std::make_unique<EndermanLookForPlayerGoal>(*this));
  targetSelector().addGoal(2, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 10, true,
             false, [](const LivingEntity &e, World &) {
               return e.typeName() == "minecraft:endermite";
             }));
  targetSelector().addGoal(
      4, std::make_unique<ResetUniversalAngerGoal<Enderman>>(*this, false));
}

bool Enderman::requiresCustomPersistence() const {
  return Monster::requiresCustomPersistence() || getCarriedBlock().has_value();
}

std::optional<BlockState> Enderman::getCarriedBlock() const {
  return entityData_.get<std::optional<BlockState>>(kDataCarryStateId);
}

void Enderman::setCarriedBlock(std::optional<BlockState> state) {
  if (state.has_value() && state->isAir()) {
    state.reset();
  }
  entityData_.set(kDataCarryStateId, state);
}

bool Enderman::isCreepy() const { return entityData_.get<bool>(kDataCreepyId); }

bool Enderman::hasBeenStaredAt() const {
  return entityData_.get<bool>(kDataStaredAtId);
}

void Enderman::setBeingStaredAt() { entityData_.set(kDataStaredAtId, true); }

void Enderman::syncDataFields() { Monster::syncDataFields(); }

void Enderman::setTarget(std::shared_ptr<LivingEntity> target) {
  Monster::setTarget(std::move(target));
  AttributeInstance &movementSpeed =
      attributes_.ensure(AttributeId::MovementSpeed);
  if (getTarget() == nullptr) {
    targetChangeTime_ = 0;
    entityData_.set(kDataCreepyId, false);
    entityData_.set(kDataStaredAtId, false);
    movementSpeed.removeModifier(kEndermanAttackingModifierId);
  } else {
    targetChangeTime_ = tickCount;
    entityData_.set(kDataCreepyId, true);
    if (!movementSpeed.hasModifier(kEndermanAttackingModifierId)) {
      movementSpeed.addTransientModifier(AttributeModifier{
          std::string(kEndermanAttackingModifierId), 0.15,
          AttributeOp::AddValue, false});
    }
  }
  refreshDirtyAttributes();
}

bool Enderman::isLookingAtMe(World &world, const ServerPlayer &player) const {
  if (player.creative || player.spectator)
    return false;
  if (player.getItemBySlot(EquipmentSlot::Head).is(Items::CARVED_PUMPKIN)) {
    return false;
  }
  constexpr double kDegToRad = std::numbers::pi / 180.0;
  const double f = static_cast<double>(player.pitch) * kDegToRad;
  const double g = static_cast<double>(-player.yaw) * kDegToRad;
  const Vec3 look{std::sin(g) * std::cos(f), -std::sin(f),
                  std::cos(g) * std::cos(f)};
  const Vec3 playerEye = player.eyePosition();
  const Vec3 targetEye = eyePosition();
  const Vec3 dir = targetEye - playerEye;
  const double dist = std::sqrt(dir.lengthSqr());
  if (dist <= 1.0e-7)
    return false;
  const Vec3 dirUnit = dir * (1.0 / dist);
  const double dot =
      look.x * dirUnit.x + look.y * dirUnit.y + look.z * dirUnit.z;
  if (dot <= 1.0 - 0.025 / dist)
    return false;
  return player.hasLineOfSight(world, *this);
}

bool Enderman::teleport(World &world) {
  if (!isAlive())
    return false;
  const double xx = position.x + (world.random.nextDouble() - 0.5) * 64.0;
  const double yy = position.y + static_cast<double>(world.random.nextInt(64) - 32);
  const double zz = position.z + (world.random.nextDouble() - 0.5) * 64.0;
  return teleportTo(world, xx, yy, zz);
}

bool Enderman::teleportTowards(World &world, const Entity &target) {
  const Vec3 rawDir{position.x - target.position.x,
                    position.y + static_cast<double>(dimensions_.height) * 0.5 -
                        target.eyePosition().y,
                    position.z - target.position.z};
  const double lenSqr = rawDir.lengthSqr();
  const Vec3 dir = lenSqr > 1.0e-7 ? rawDir.normalize() : Vec3{1.0, 0.0, 0.0};
  const double xx =
      position.x + (world.random.nextDouble() - 0.5) * 8.0 - dir.x * 16.0;
  const double yy =
      position.y + static_cast<double>(world.random.nextInt(16) - 8) -
      dir.y * 16.0;
  const double zz =
      position.z + (world.random.nextDouble() - 0.5) * 8.0 - dir.z * 16.0;
  return teleportTo(world, xx, yy, zz);
}

bool Enderman::teleportTo(World &world, double x, double y, double z) {
  Pos pos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)),
          static_cast<int>(std::floor(z))};
  while (pos.y > world.minY() && !blocksMotion(world.getBlock(pos))) {
    --pos.y;
  }
  const BlockState state = world.getBlock(pos);
  if (!blocksMotion(state) || isWaterBlockState(state)) {
    return false;
  }
  return randomTeleportEntity(*this, world, x, y, z);
}

void Enderman::aiStep(World &world) {
  jumping = false;
  Monster::aiStep(world);
}

void Enderman::customServerAiStep(World &world) {
  if (getTarget() != nullptr && !anger_.isAngry()) {
    anger_.startPersistentAngerTimer(world.random, 400, 780);
  }
  anger_.updatePersistentAnger(*this, world, true);
  if (world.dimension().hasSkyLight && !world.dimension().hasFixedTime &&
      world.skyDarken < 4 && tickCount >= targetChangeTime_ + 600) {
    const float br = getLightLevelDependentMagicValue(world);
    if (br > 0.5f && world.canSeeSky(blockPosition()) &&
        world.random.nextFloat() * 30.0f < (br - 0.4f) * 2.0f) {
      setTarget(nullptr);
      teleport(world);
    }
  }
  Monster::customServerAiStep(world);
}

bool Enderman::hurtServer(World &world, const DamageSource &source,
                          float amount) {
  if (isDeadOrDying() || (isInvulnerable() && !source.bypassesInvulnerability))
    return false;
  const auto *potion = dynamic_cast<const ThrownPotion *>(source.directEntity);
  if (source.isProjectile || source.kind == DamageKind::Projectile ||
      potion != nullptr) {
    const bool hurtWithWater = potion && potion->isWater() &&
                               Monster::hurtServer(world, source, amount);
    for (int i = 0; i < 64; ++i) {
      if (teleport(world))
        return true;
    }
    return hurtWithWater;
  }
  const bool result = Monster::hurtServer(world, source, amount);
  const bool causedByLiving =
      source.causingEntity != nullptr && source.causingEntity->isLiving();
  if (!causedByLiving && world.random.nextInt(10) != 0) {
    teleport(world);
  }
  return result;
}

void Enderman::dropCustomDeathLoot(World &world, const DamageSource &source,
                                   bool killedByPlayer) {
  Monster::dropCustomDeathLoot(world, source, killedByPlayer);
  const auto carried = getCarriedBlock();
  if (!carried)
    return;

  // VanillaEnchantmentProviders.ENDERMAN_LOOT_DROP is Silk Touch I.
  const auto tool = withItemEnchantment(itemStack("minecraft:diamond_axe", 1),
                                        "minecraft:silk_touch", 1);
  BlockDropsContext ctx;
  ctx.tool = &tool;
  ctx.breaker = this;
  if (auto drops = carried->block().getDrops(world, blockPosition(), *carried,
                                             ctx)) {
    for (const auto &stack : *drops)
      spawnAtLocation(world, stack);
    return;
  }

  // The carried state has no block entity. World::evaluateBlockLoot would
  // read the block entity at our feet and use the block center as origin.
  if (const auto *table =
          findBlockLootTable(carried->name(), world.lootTables())) {
    LootParams params;
    params.world = &world;
    params.origin = position;
    params.blockState = *carried;
    params.tool = &tool;
    params.thisEntity = this;
    for (const auto &stack : table->getRandomItems(params))
      spawnAtLocation(world, stack);
  }
}

bool Enderman::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "carriedBlockState" || name == "AngerTime" ||
         name == "AngryAt" || name == "anger_end_time" || name == "angry_at" ||
         Monster::isAllowedAdditionalSaveField(name);
}

void Enderman::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  if (const auto carried = getCarriedBlock()) {
    entity_nbt::addTag(compound, "carriedBlockState",
                       entity_nbt::encodeBlockStateTag(*carried));
  }
  anger_.addPersistentAngerSaveData(compound);
}

void Enderman::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *carriedTag =
          entity_nbt::field(compound, "carriedBlockState")) {
    BlockState state;
    if (entity_nbt::decodeBlockStateTag(*carriedTag, state) && !state.isAir()) {
      setCarriedBlock(state);
    } else {
      setCarriedBlock(std::nullopt);
    }
  } else {
    setCarriedBlock(std::nullopt);
  }
  anger_.readPersistentAngerSaveData(nullptr, compound);
  Monster::readAdditionalSaveData(compound);
}

} // namespace tuff
