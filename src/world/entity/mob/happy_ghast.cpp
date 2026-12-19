#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace tuff {
namespace {

class HappyGhastFlyNodeEvaluator final : public WalkNodeEvaluator {
public:
  void prepare(World &world, const Mob &mob,
               const PathfindingMalusTable *malus = nullptr) override {
    WalkNodeEvaluator::prepare(world, mob, malus);
    setCanPassDoors(false);
    setCanOpenDoors(false);
    setCanFloat(true);
  }
};

class HappyGhastPathNavigation final : public PathNavigation {
public:
  explicit HappyGhastPathNavigation(Mob &mob) : PathNavigation(mob) {
    ensurePathFinder();
  }

  bool canNavigateGround() const noexcept override { return false; }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) override {
    auto evaluator = std::make_unique<HappyGhastFlyNodeEvaluator>();
    nodeEvaluator_ = evaluator.get();
    return std::make_unique<PathFinder>(std::move(evaluator), maxVisitedNodes);
  }

  bool canUpdatePath() const override { return true; }
  Vec3 getTempMobPos(World &) const override { return mob_.position; }
  bool canMoveDirectly(const Vec3 &, const Vec3 &) const override {
    return false;
  }
};

void consumePlayerItem(ServerPlayer &player, const ItemStack &held) {
  if (player.creative)
    return;
  ItemStack next = held;
  --next.count;
  player.setItemSlot(EquipmentSlot::MainHand,
                     next.count > 0 ? std::move(next) : ItemStack{});
}

class HappyGhastTemptSensor final : public Sensor {
public:
  explicit HappyGhastTemptSensor(int scanRate = 10) : Sensor(scanRate) {}

  std::vector<MemoryModuleType> requiredMemories() const override {
    return {MemoryModuleType::TemptingPlayer};
  }

  void doTick(World &world, LivingEntity &body) override {
    if (!brain_)
      return;
    std::shared_ptr<ServerPlayer> best;
    double bestDistSq = 16.0 * 16.0 + 1.0;
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
        continue;
      const double dSq = body.distanceToSqr(*sp);
      if (dSq > bestDistSq)
        continue;
      const auto isTempt = [&](const ItemStack &stack) {
        return !stack.empty() && stack.item() != nullptr &&
               world.hasTag(*stack.item(), ItemTag::HappyGhastTemptItems);
      };
      const bool mainTempt = isTempt(sp->getItemBySlot(EquipmentSlot::MainHand));
      const bool offTempt = isTempt(sp->getItemBySlot(EquipmentSlot::OffHand));
      if (mainTempt || offTempt) {
        if (auto locked = std::dynamic_pointer_cast<ServerPlayer>(
                sp->weak_from_this().lock())) {
          bestDistSq = dSq;
          best = std::move(locked);
        }
      }
    }
    if (best) {
      brain_->setMemory(MemoryModuleType::TemptingPlayer,
                        std::weak_ptr<Entity>(best));
    } else {
      brain_->eraseMemory(MemoryModuleType::TemptingPlayer);
    }
  }
};

class HappyGhastFollowTemptBehavior final : public Behavior {
public:
  HappyGhastFollowTemptBehavior()
      : Behavior({{MemoryModuleType::TemptingPlayer, MemoryStatus::ValuePresent}},
                 20, 40) {}

protected:
  bool canStillUse(World &, LivingEntity &body, std::int64_t) override {
    auto *hg = dynamic_cast<HappyGhast *>(&body);
    return hg && !hg->isOnStillTimeout() && brain_ &&
           brain_->hasMemoryValue(MemoryModuleType::TemptingPlayer);
  }
  void tick(World &world, LivingEntity &body, std::int64_t) override {
    auto *hg = dynamic_cast<HappyGhast *>(&body);
    if (!hg || !brain_ || hg->isOnStillTimeout())
      return;
    const auto wp =
        brain_->getMemoryAs<std::weak_ptr<Entity>>(MemoryModuleType::TemptingPlayer);
    if (!wp.has_value())
      return;
    auto sp = wp->lock();
    if (!sp)
      return;
    if (hg->distanceToSqr(*sp) <= 9.0) {
      hg->navigation().stop();
      return;
    }
    hg->lookControl().setLookAt(*sp, 30.0f, 30.0f);
    hg->moveControl().setWantedPosition(sp->position.x, sp->position.y + 1.0,
                                        sp->position.z, 1.25);
    hg->navigation().moveTo(world, sp->position.x, sp->position.y + 1.0,
                            sp->position.z, 1.25);
  }
};

class HappyGhastFollowTemptGoal final : public Goal {
public:
  explicit HappyGhastFollowTemptGoal(HappyGhast &ghast) : ghast_(ghast) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (ghast_.isBaby() || ghast_.isOnStillTimeout() || ghast_.isVehicle())
      return false;
    double bestDistSq = 16.0 * 16.0;
    target_.reset();
    for (Entity *e : world.players()) {
      auto *sp = dynamic_cast<ServerPlayer *>(e);
      if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
        continue;
      const auto isTempt = [&](const ItemStack &stack) {
        return !stack.empty() && stack.item() != nullptr &&
               world.hasTag(*stack.item(), ItemTag::HappyGhastTemptItems);
      };
      const bool tempt =
          isTempt(sp->getItemBySlot(EquipmentSlot::MainHand)) ||
          isTempt(sp->getItemBySlot(EquipmentSlot::OffHand));
      if (!tempt)
        continue;
      const double dSq = ghast_.distanceToSqr(*sp);
      if (dSq < bestDistSq) {
        bestDistSq = dSq;
        target_ = sp->weak_from_this();
      }
    }
    return !target_.expired();
  }

  bool canContinueToUse(World &) override {
    auto sp = target_.lock();
    return sp && !sp->isRemoved() && !ghast_.isOnStillTimeout() &&
           !ghast_.isVehicle() && ghast_.distanceToSqr(*sp) <= 256.0;
  }

  void tick(World &world) override {
    auto sp = target_.lock();
    if (!sp)
      return;
    if (ghast_.distanceToSqr(*sp) <= 49.0) {
      ghast_.navigation().stop();
      return;
    }
    ghast_.lookControl().setLookAt(*sp, 30.0f, 30.0f);
    ghast_.moveControl().setWantedPosition(sp->position.x, sp->position.y + 1.5,
                                            sp->position.z, 1.1);
    ghast_.navigation().moveTo(world, sp->position.x, sp->position.y + 1.5,
                               sp->position.z, 1.1);
  }

private:
  HappyGhast &ghast_;
  std::weak_ptr<Entity> target_;
};

} // namespace

// ===========================================================================
// HappyGhast
// ===========================================================================

HappyGhast::HappyGhast(std::string_view typeId) : Animal(typeId) {
  attributes_.ensure(AttributeId::FlyingSpeed);
  attributes_.setBaseValue(AttributeId::FlyingSpeed, 0.05);
  entityData_.define(kDataIsLeashHolderId, EntityDataSerializer::Boolean,
                     false);
  entityData_.define(kDataStaysStillId, EntityDataSerializer::Boolean, false);
  initBrain();
}

void HappyGhast::initBrain() {
  brain_.registerMemory(MemoryModuleType::TemptingPlayer);
  brain_.registerMemory(MemoryModuleType::WalkTarget);
  brain_.registerMemory(MemoryModuleType::LookTarget);

  brain_.addSensor(std::make_unique<HappyGhastTemptSensor>(10));

  std::vector<std::pair<int, std::unique_ptr<Behavior>>> idle;
  idle.emplace_back(1, std::make_unique<HappyGhastFollowTemptBehavior>());
  brain_.addActivity(Activity::Idle, std::move(idle));

  brain_.setCoreActivities({Activity::Core});
  brain_.setDefaultActivity(Activity::Idle);
  brain_.useDefaultActivity();
}

std::unique_ptr<PathNavigation> HappyGhast::createNavigation() {
  return std::make_unique<HappyGhastPathNavigation>(*this);
}

std::unique_ptr<MoveControl> HappyGhast::createMoveControl() {
  return std::make_unique<FlyingMoveControl>(*this, 20, true);
}

void HappyGhast::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<HappyGhastFollowTemptGoal>(*this));
}

bool HappyGhast::staysStill() const {
  return entityData_.get<bool>(kDataStaysStillId);
}

bool HappyGhast::isOnStillTimeout() const {
  return staysStill() || serverStillTimeout_ > 0;
}

void HappyGhast::setServerStillTimeout(int ticks) {
  serverStillTimeout_ = std::max(0, ticks);
  entityData_.set(kDataStaysStillId, serverStillTimeout_ > 0);
}

bool HappyGhast::isLeashHolder() const {
  return entityData_.get<bool>(kDataIsLeashHolderId);
}

void HappyGhast::setLeashHolder(bool holder) {
  entityData_.set(kDataIsLeashHolderId, holder);
}

bool HappyGhast::canAddPassenger(const Entity &) const {
  return passengers_.size() < kMaxPassengers;
}

std::shared_ptr<Entity> HappyGhast::getControllingPassenger() const {
  if (isHarnessed() && !isOnStillTimeout() && !passengers_.empty()) {
    if (auto first = passengers_.front().lock(); first && first->isPlayer())
      return first;
  }
  return nullptr;
}

EntityDimensions HappyGhast::getDimensions(Pose pose) const {
  EntityDimensions dims = PathfinderMob::getDimensions(pose);
  if (isBaby() && pose != Pose::Sleeping) {
    dims = dims.scale(kBabyScale);
  }
  return dims;
}

bool HappyGhast::isFood(const ItemStack &stack) const {
  return !stack.empty() && stack.item() != nullptr &&
         tagBundle().hasTag(*stack.item(), ItemTag::HappyGhastFood);
}

std::shared_ptr<AgeableMob> HappyGhast::getBreedOffspring(World &,
                                                          const AgeableMob &) {
  return std::make_shared<HappyGhast>();
}

bool HappyGhast::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (isBaby()) {
    if (isFood(held)) {
      consumePlayerItem(player, held);
      ageUp(AgeableMob::getSpeedUpSecondsWhenFeeding(
          std::max(0, -getAge())));
      return true;
    }
    return false;
  }
  if (!held.empty() && held.item() != nullptr &&
      world.hasTag(*held.item(), ItemTag::Harnesses) && !isHarnessed()) {
    ItemStack copy = held;
    copy.count = 1;
    setItemSlot(EquipmentSlot::Body, std::move(copy));
    consumePlayerItem(player, held);
    world.playEntitySound("minecraft:entity.happy_ghast.harness_equip",
                          SoundSource::Neutral, *this, 1.0f, 1.0f);
    return true;
  }
  if (isHarnessed() && !player.isShiftKeyDown()) {
    return player.startRiding(*this);
  }
  return Animal::interact(world, player);
}

float HappyGhast::getWalkTargetValue(World &world, Pos pos) const {
  if (!world.getBlock(pos).isAir())
    return 0.0f;
  const bool below1 = world.getBlock(pos.relative(Direction::Down)).isAir();
  const bool below2 =
      world.getBlock(Pos{pos.x, pos.y - 2, pos.z}).isAir();
  return (below1 && !below2) ? 10.0f : 5.0f;
}

bool HappyGhast::scanPlayerAboveGhast(const World &world) const {
  const Aabb bb = boundingBox();
  const double halfY = (bb.maxY - bb.minY) * 0.5;
  const Aabb detection{bb.minX - 1.0, bb.maxY - 1.0e-5, bb.minZ - 1.0,
                       bb.maxX + 1.0, bb.maxY + halfY,  bb.maxZ + 1.0};
  for (Entity *e : world.players()) {
    auto *sp = dynamic_cast<ServerPlayer *>(e);
    if (!sp || sp->isRemoved() || sp->spectator || !sp->isAlive())
      continue;
    if (&sp->getRootVehicle() == this)
      continue;
    if (sp->boundingBox().intersects(detection))
      return true;
  }
  return false;
}

void HappyGhast::continuousHeal(const World &world) {
  if (!isAlive() || health() >= maxHealth())
    return;
  constexpr float kCloudBottom = 192.33f;
  constexpr float kCloudTop = kCloudBottom + 4.0f;
  const auto &dimensionId = world.dimension().id;
  const bool inClouds =
      (dimensionId == "minecraft:overworld" ||
       dimensionId == "minecraft:overworld_caves") &&
      boundingBox().maxY >= kCloudBottom && position.y <= kCloudTop;
  const bool fastHeal =
      inClouds || world.precipitationAt(blockPosition()) != Precipitation::None;
  const int interval = fastHeal ? kFastHealingTicks : kSlowHealingTicks;
  if (tickCount > 0 && tickCount % interval == 0)
    heal(1.0f);
}

void HappyGhast::tick(World &world) {
  Animal::tick(world);
  if (leashHolderTime_ > 0)
    --leashHolderTime_;
  setLeashHolder(leashHolderTime_ > 0);
  if (serverStillTimeout_ > 0) {
    if (tickCount > 60)
      setServerStillTimeout(serverStillTimeout_ - 1);
  }
  if (scanPlayerAboveGhast(world))
    setServerStillTimeout(kMaxStillTimeout);
  if (isOnStillTimeout()) {
    navigation().stop();
    setDeltaMovement(0.0, 0.0, 0.0);
  }
}

void HappyGhast::aiStep(World &world) {
  Animal::aiStep(world);
  continuousHeal(world);
}

void HappyGhast::customServerAiStep(World &world) {
  if (isBaby()) {
    brain_.tick(world, *this);
    static constexpr std::array<Activity, 1> kActivities{Activity::Idle};
    brain_.setActiveActivityToFirstValid(kActivities);
  }
  Animal::customServerAiStep(world);
}

void HappyGhast::travel(World &world, Vec3 input) {
  if (isEffectiveAi()) {
    if (isOnStillTimeout()) {
      setDeltaMovement(0.0, 0.0, 0.0);
      return;
    }
    const float speed =
        static_cast<float>(attributeValue(AttributeId::FlyingSpeed)) *
        5.0f / 3.0f;
    moveRelative(speed, input);
    move(world, MoverType::Self, deltaMovement);
    deltaMovement = deltaMovement * 0.91;
  } else {
    Animal::travel(world, input);
  }
}

void HappyGhast::syncDataFields() { Animal::syncDataFields(); }

void HappyGhast::addAdditionalSaveData(nbt::Tag &compound) const {
  Animal::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "still_timeout",
                     entity_nbt::intTag(3, serverStillTimeout_));
}

void HappyGhast::readAdditionalSaveData(const nbt::Tag &compound) {
  Animal::readAdditionalSaveData(compound);
  setServerStillTimeout(static_cast<int>(
      entity_nbt::integerField(compound, "still_timeout").value_or(0)));
}

bool HappyGhast::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "still_timeout" ||
         Animal::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
