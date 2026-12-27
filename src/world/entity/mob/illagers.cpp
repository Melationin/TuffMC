#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/mob/illagers.hpp"

#include "tuff/core/shapes.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/ai/control/move_control.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/path_type.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob/livestock.hpp"
#include "tuff/world/entity/mob/npc.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/level_effects.hpp"
#include "tuff/world/level/poi.hpp"
#include "tuff/world/level/raid.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kDegToRad = static_cast<float>(kPi / 180.0);
constexpr float kRadToDeg = static_cast<float>(180.0 / kPi);

void addIllagerStandardTargets(Mob &mob) {
  using Nearest = NearestAttackableTargetGoal;
  const bool ravager = dynamic_cast<Ravager *>(&mob) != nullptr;
  const bool illusioner = dynamic_cast<Illusioner *>(&mob) != nullptr;
  const bool caster = illusioner || dynamic_cast<Evoker *>(&mob);
  const bool seeVillager = ravager || dynamic_cast<Vindicator *>(&mob);
  const int base = ravager ? 2 : 1;
  mob.targetSelector().addGoal(base,
                               std::make_unique<HurtByTargetGoal>(
                                   static_cast<PathfinderMob &>(mob), true));
  auto add = [&](int priority, Nearest::TargetClass kind, bool sight,
                 int memory, TargetingConditions::Selector filter) {
    auto goal = std::make_unique<Nearest>(mob, kind, 10, sight, false,
                                          std::move(filter));
    goal->setUnseenMemoryTicks(memory);
    mob.targetSelector().addGoal(priority, std::move(goal));
  };
  add(base + 1, Nearest::TargetClass::Player, true, caster ? 300 : 60, {});
  add(base + 2, Nearest::TargetClass::Living, seeVillager, caster ? 300 : 60,
      [](const LivingEntity &e, World &) {
        auto *villager = dynamic_cast<const AbstractVillager *>(&e);
        return villager && !villager->isBaby();
      });
  add(base + 2, Nearest::TargetClass::Living, !caster, illusioner ? 300 : 60,
      [](const LivingEntity &e, World &) {
        return e.typeName() == "minecraft:iron_golem";
      });
}

ItemStack makeEnchantedItem(const Item &item, std::string_view enchId,
                            int level) {
  ItemComponentData comp;
  comp.getOrEmplace<ComponentId::Enchantments>()[std::string(enchId)] = level;
  return withItemComponents(ItemStack(item, 1), std::move(comp));
}

bool isWoodenDoorAt(World &world, Pos pos) {
  const BlockState state = world.getBlock(pos);
  return world.hasBlockTag(state, "minecraft:wooden_doors").value_or(false);
}

// ---------------------------------------------------------------------------
// PatrollingMonster::LongDistancePatrolGoal
// ---------------------------------------------------------------------------

class LongDistancePatrolGoal final : public Goal {
public:
  LongDistancePatrolGoal(PatrollingMonster &mob, double speedModifier,
                         double leaderSpeedModifier)
      : mob_(mob), speedModifier_(speedModifier),
        leaderSpeedModifier_(leaderSpeedModifier) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    const bool onCooldown = world.gameTime() < cooldownUntil_;
    return mob_.isPatrolling() && !mob_.getTarget() && !mob_.isVehicle() &&
           mob_.hasPatrolTarget() && !onCooldown;
  }

  void tick(World &world) override {
    const bool isLeader = mob_.isPatrolLeader();
    auto &nav = mob_.navigation();
    if (!nav.isDone())
      return;
    std::vector<std::shared_ptr<PatrollingMonster>> companions;
    const Aabb area = mob_.boundingBox().inflate(16.0);
    for (const auto &ent : world.entities) {
      if (!ent || ent.get() == &mob_ || ent->isRemoved())
        continue;
      if (auto p = std::dynamic_pointer_cast<PatrollingMonster>(ent);
          p && p->canJoinPatrol() && area.intersects(p->boundingBox())) {
        companions.push_back(std::move(p));
      }
    }
    if (mob_.isPatrolling() && companions.empty()) {
      mob_.setPatrolling(false);
      return;
    }
    const std::optional<Pos> patrolTarget = mob_.patrolTarget();
    if (!patrolTarget.has_value())
      return;
    if (isLeader &&
        mob_.distanceToSqr(Vec3{patrolTarget->x + 0.5, patrolTarget->y + 0.0,
                                patrolTarget->z + 0.5}) < 100.0) {
      mob_.findPatrolTarget(world.random);
      return;
    }
    const Vec3 longTarget{patrolTarget->x + 0.5,
                          static_cast<double>(patrolTarget->y),
                          patrolTarget->z + 0.5};
    const Vec3 self = mob_.position;
    const Vec3 diff = self - longTarget;
    const float cos90 = std::cos(static_cast<float>(kPi * 0.5));
    const float sin90 = std::sin(static_cast<float>(kPi * 0.5));
    const Vec3 rotated{diff.x * cos90 + diff.z * sin90, diff.y,
                       -diff.x * sin90 + diff.z * cos90};
    Vec3 dir = (longTarget + rotated * 0.4) - self;
    const double len = dir.length();
    if (len > 1.0e-6)
      dir = dir * (10.0 / len);
    const Vec3 moveTarget = self + dir;
    const int tx = static_cast<int>(std::floor(moveTarget.x));
    const int tz = static_cast<int>(std::floor(moveTarget.z));
    const int ty =
        world.height(HeightmapType::MotionBlockingNoLeaves, tx, tz) + 1;
    if (!nav.moveTo(world, tx, ty, tz,
                    isLeader ? leaderSpeedModifier_ : speedModifier_)) {
      const int rx = mob_.blockPosition().x - 8 + world.random.nextInt(16);
      const int rz = mob_.blockPosition().z - 8 + world.random.nextInt(16);
      const int ry =
          world.height(HeightmapType::MotionBlockingNoLeaves, rx, rz) + 1;
      nav.moveTo(world, rx, ry, rz, speedModifier_);
      cooldownUntil_ = world.gameTime() + 200;
    } else if (isLeader) {
      for (const auto &c : companions)
        c->setPatrolTarget(Pos{tx, ty, tz});
    }
  }

private:
  PatrollingMonster &mob_;
  double speedModifier_ = 0.7;
  double leaderSpeedModifier_ = 0.595;
  std::int64_t cooldownUntil_ = -1;
};

// ---------------------------------------------------------------------------
// Raider Goals
// ---------------------------------------------------------------------------

class ObtainRaidLeaderBannerGoal final : public Goal {
public:
  explicit ObtainRaidLeaderBannerGoal(Raider &mob) : mob_(mob) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (!canPickUpBanner())
      return false;

    const auto now = world.gameTime();
    const double range = mob_.attributeValue(AttributeId::FollowRange);
    const Aabb area = mob_.boundingBox().inflate(range, 8.0, range);
    BannerCache nextCache;
    for (Entity *entity : world.entitiesIn(area)) {
      auto *banner = dynamic_cast<ItemEntity *>(entity);
      if (!banner || banner->pickupDelay > 0 || !banner->isAlive() ||
          !matchesBanner(banner->item))
        continue;

      const auto cached = unreachableUntil_.find(banner->id);
      if (cached != unreachableUntil_.end() && now < cached->second) {
        nextCache.emplace(banner->id, cached->second);
        continue;
      }
      auto path = mob_.navigation().createPath(world, *banner, 1);
      if (path && path->canReach()) {
        pathTarget_ = path->getTarget();
        pendingPath_ = std::move(path);
        targetBanner_ = std::static_pointer_cast<ItemEntity>(
            banner->weak_from_this().lock());
        return true;
      }
      nextCache.emplace(banner->id, now + 600);
    }
    // Raider.java only replaces the cache when the entire search fails.
    unreachableUntil_ = std::move(nextCache);
    return false;
  }

  bool canContinueToUse(World &) override {
    const auto banner = targetBanner_.lock();
    // Navigation owns the path after start() and may replace it on a replan.
    const Path *path = mob_.navigation().getPath();
    return banner && !banner->isRemoved() && path && !path->isDone() &&
           path->canReach() && path->getTarget() == pathTarget_ &&
           canPickUpBanner();
  }

  void start(World &world) override {
    mob_.navigation().moveTo(world, std::move(pendingPath_), 1.15f);
  }

  void stop(World &) override {
    pendingPath_.reset();
    targetBanner_.reset();
  }

  void tick(World &world) override {
    if (auto banner = targetBanner_.lock();
        banner && !banner->isRemoved() &&
        mob_.distanceToSqr(*banner) < 1.414 * 1.414)
      mob_.pickUpItem(world, *banner);
  }

private:
  static bool matchesBanner(const ItemStack &stack) {
    static const ItemStack banner = Raid::getOminousBannerInstance();
    return stack.count == banner.count && stack.isSameItemSameComponents(banner);
  }

  bool canPickUpBanner() const {
    const auto raid = mob_.currentRaidShared();
    if (!raid || !raid->isActive() || raid->isOver() || !mob_.canBeLeader() ||
        matchesBanner(mob_.getItemBySlot(EquipmentSlot::Head)))
      return false;
    const auto leader = raid->getLeader(mob_.wave());
    return !leader || !leader->isAlive();
  }

  using BannerCache = std::unordered_map<int, std::int64_t>;
  Raider &mob_;
  BannerCache unreachableUntil_;
  std::unique_ptr<Path> pendingPath_;
  Pos pathTarget_{};
  std::weak_ptr<ItemEntity> targetBanner_;
};

class PathfindToRaidGoal final : public Goal {
public:
  explicit PathfindToRaidGoal(Raider &mob) : mob_(mob) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    return !mob_.getTarget() && !mob_.getControllingPassenger() &&
           mob_.hasActiveRaid() && mob_.currentRaid() != nullptr &&
           !mob_.currentRaid()->isOver() &&
           !world.isVillage(mob_.blockPosition());
  }

  bool canContinueToUse(World &world) override {
    return mob_.hasActiveRaid() && mob_.currentRaid() != nullptr &&
           !mob_.currentRaid()->isOver() &&
           !world.isVillage(mob_.blockPosition());
  }

  void tick(World &world) override {
    if (!mob_.hasActiveRaid() || !mob_.currentRaid())
      return;
    if (mob_.tickCount > recruitmentTick_) {
      recruitmentTick_ = mob_.tickCount + 20;
      const Aabb box = mob_.boundingBox().inflate(16.0);
      for (const auto &ent : world.entities) {
        if (!ent || ent.get() == &mob_ || ent->isRemoved())
          continue;
        if (auto r = std::dynamic_pointer_cast<Raider>(ent)) {
          if (!r->hasActiveRaid() && Raids::canJoinRaid(*r) &&
              box.intersects(r->boundingBox())) {
            mob_.currentRaid()->joinRaid(world, mob_.currentRaid()->groupsSpawned(),
                                         r, std::nullopt, true);
          }
        }
      }
    }
    if (mob_.navigation().isDone()) {
      const Pos c = mob_.currentRaid()->center();
      if (const auto step = DefaultRandomPos::getPosTowards(
              world, mob_, 15, 4, {c.x + .5, double(c.y), c.z + .5},
              std::numbers::pi_v<float> / 2))
        mob_.navigation().moveTo(world, step->x, step->y, step->z, 1.0);
    }
  }

private:
  Raider &mob_;
  int recruitmentTick_ = 0;
};

class RaiderCelebrationGoal final : public Goal {
public:
  explicit RaiderCelebrationGoal(Raider &mob) : mob_(mob) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &) override {
    Raid *raid = mob_.currentRaid();
    return mob_.isAlive() && !mob_.getTarget() && raid != nullptr &&
           raid->isLoss();
  }

  void start(World &) override { mob_.setCelebrating(true); }
  void stop(World &) override { mob_.setCelebrating(false); }

  void tick(World &world) override {
    if (!mob_.isPassenger() && world.random.nextInt(50) == 0) {
      mob_.jumpControl().jump();
    }
  }

private:
  Raider &mob_;
};

class RaiderMoveThroughVillageGoal final : public Goal {
public:
  RaiderMoveThroughVillageGoal(Raider &mob, double speedModifier,
                               int distanceToPoi)
      : mob_(mob), speedModifier_(speedModifier),
        distanceToPoi_(distanceToPoi) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (visited_.size() > 2)
      visited_.erase(visited_.begin());
    if (!mob_.hasActiveRaid() || !mob_.currentRaid() ||
        mob_.currentRaid()->isOver() || mob_.getTarget()) {
      return false;
    }
    const Pos bp = mob_.blockPosition();
    const auto home = world.pois().getRandom(
        {bp.x, bp.y, bp.z}, 48, poiTypeMask(PoiTypeId::Home), PoiOccupancy::Any,
        mob_.getRandom(), [this](PoiPos p) {
          return std::find(visited_.begin(), visited_.end(),
                           Pos{p.x, p.y, p.z}) == visited_.end();
        });
    if (!home)
      return false;
    poiPos_ = {home->x, home->y, home->z};
    return true;
  }

  bool canContinueToUse(World &) override {
    if (mob_.navigation().isDone() || stuck_)
      return false;
    const double r =
        static_cast<double>(mob_.dimensions().width) + distanceToPoi_;
    return mob_.distanceToSqr(Vec3{poiPos_.x + 0.5, poiPos_.y + 0.5,
                                   poiPos_.z + 0.5}) >= r * r;
  }

  void start(World &world) override {
    mob_.noActionTime = 0;
    mob_.navigation().moveTo(world, poiPos_.x, poiPos_.y, poiPos_.z,
                             speedModifier_);
    stuck_ = false;
  }

  void tick(World &world) override {
    if (!mob_.navigation().isDone())
      return;
    const Vec3 dest{poiPos_.x + .5, double(poiPos_.y), poiPos_.z + .5};
    auto step = DefaultRandomPos::getPosTowards(world, mob_, 16, 7, dest,
                                                std::numbers::pi / 10);
    if (!step)
      step = DefaultRandomPos::getPosTowards(world, mob_, 8, 7, dest,
                                             std::numbers::pi_v<float> / 2);
    if (!step) {
      stuck_ = true;
      return;
    }
    mob_.navigation().moveTo(world, step->x, step->y, step->z, speedModifier_);
  }

  void stop(World &) override {
    const double r = static_cast<double>(distanceToPoi_);
    if (mob_.distanceToSqr(
            Vec3{poiPos_.x + 0.5, poiPos_.y + 0.5, poiPos_.z + 0.5}) < r * r) {
      visited_.push_back(poiPos_);
    }
  }

private:
  Raider &mob_;
  double speedModifier_ = 1.05;
  int distanceToPoi_ = 1;
  Pos poiPos_{};
  std::vector<Pos> visited_;
  bool stuck_ = false;
};

class HoldGroundAttackGoal final : public Goal {
public:
  HoldGroundAttackGoal(AbstractIllager &mob, float hostileRadius)
      : mob_(mob), hostileRadiusSqr_(hostileRadius * hostileRadius) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &) override {
    const auto lastHurt = mob_.lastHurtByMob();
    return mob_.currentRaid() == nullptr && mob_.isPatrolling() &&
           mob_.getTarget() != nullptr && !mob_.isAggressive() &&
           (!lastHurt || !lastHurt->isPlayer());
  }

  void start(World &world) override {
    mob_.navigation().stop();
    const Aabb area = mob_.boundingBox().inflate(8.0);
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved() || ent.get() == &mob_)
        continue;
      if (auto *r = dynamic_cast<Raider *>(ent.get());
          r && area.intersects(r->boundingBox())) {
        r->setTarget(mob_.getTarget());
      }
    }
  }

  void stop(World &world) override {
    const auto target = mob_.getTarget();
    if (target) {
      const Aabb area = mob_.boundingBox().inflate(8.0);
      for (const auto &ent : world.entities) {
        if (!ent || ent->isRemoved() || ent.get() == &mob_)
          continue;
        if (auto *r = dynamic_cast<Raider *>(ent.get());
            r && area.intersects(r->boundingBox())) {
          r->setTarget(target);
          r->setAggressive(true);
        }
      }
      mob_.setAggressive(true);
    }
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &) override {
    const auto target = mob_.getTarget();
    if (!target)
      return;
    if (mob_.distanceToSqr(*target) > hostileRadiusSqr_) {
      mob_.lookControl().setLookAt(*target, 30.0f, 30.0f);
    } else {
      mob_.setAggressive(true);
    }
  }

private:
  AbstractIllager &mob_;
  float hostileRadiusSqr_ = 100.0f;
};

// ---------------------------------------------------------------------------
// Spellcaster Goals
// ---------------------------------------------------------------------------

class SpellcasterCastingSpellGoal final : public Goal {
public:
  explicit SpellcasterCastingSpellGoal(SpellcasterIllager &mob) : mob_(mob) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &) override { return mob_.spellCastingTime() > 0; }
  void start(World &) override { mob_.navigation().stop(); }
  void stop(World &) override {
    mob_.setIsCastingSpell(SpellcasterIllager::IllagerSpell::None);
  }
  void tick(World &) override {
    if (const auto target = mob_.getTarget()) {
      mob_.lookControl().setLookAt(*target,
                                   static_cast<float>(mob_.getMaxHeadYRot()),
                                   static_cast<float>(mob_.getMaxHeadXRot()));
    }
  }

private:
  SpellcasterIllager &mob_;
};

class SpellcasterUseSpellGoal : public Goal {
public:
  explicit SpellcasterUseSpellGoal(SpellcasterIllager &mob) : mob_(mob) {}

  bool canUse(World &) override {
    const auto target = mob_.getTarget();
    if (!target || !target->isAlive())
      return false;
    if (mob_.isCastingSpell())
      return false;
    return mob_.tickCount >= nextAttackTickCount_;
  }

  bool canContinueToUse(World &) override {
    const auto target = mob_.getTarget();
    return target && target->isAlive() && attackWarmupDelay_ > 0;
  }

  void start(World &) override {
    attackWarmupDelay_ = reducedTickDelay(castWarmupTime());
    mob_.setSpellCastingTime(castingTime());
    nextAttackTickCount_ = mob_.tickCount + castingInterval();
    mob_.setIsCastingSpell(spell());
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    --attackWarmupDelay_;
    if (attackWarmupDelay_ == 0) {
      performSpellCasting(world);
    }
  }

protected:
  virtual void performSpellCasting(World &world) = 0;
  virtual int castWarmupTime() const { return 20; }
  virtual int castingTime() const = 0;
  virtual int castingInterval() const = 0;
  virtual SpellcasterIllager::IllagerSpell spell() const = 0;

  SpellcasterIllager &mob_;
  int attackWarmupDelay_ = 0;
  int nextAttackTickCount_ = 0;
};

// ---------------------------------------------------------------------------
// Pillager Crossbow Goal
// ---------------------------------------------------------------------------

EquipmentSlot pillagerCrossbowHand(const Pillager &pillager) {
  return pillager.getItemBySlot(EquipmentSlot::MainHand).is(Items::CROSSBOW)
             ? EquipmentSlot::MainHand
             : EquipmentSlot::OffHand;
}

bool isLoadedCrossbow(const ItemStack &stack) {
  if (!stack.is(Items::CROSSBOW) || !stack.components)
    return false;
  const auto *cp = stack.components->get<ComponentId::ChargedProjectiles>();
  return cp && !cp->empty();
}

class PillagerCrossbowAttackGoal final : public Goal {
public:
  PillagerCrossbowAttackGoal(Pillager &mob, double speedModifier,
                             float attackRadius)
      : mob_(mob), speedModifier_(speedModifier),
        attackRadiusSqr_(attackRadius * attackRadius) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &) override {
    const auto target = mob_.getTarget();
    return target && target->isAlive() &&
           mob_.getItemBySlot(pillagerCrossbowHand(mob_)).is(Items::CROSSBOW);
  }

  bool canContinueToUse(World &world) override {
    return canUse(world) &&
           (!mob_.navigation().isDone() || state_ != State::Uncharged);
  }

  void stop(World &) override {
    mob_.setAggressive(false);
    mob_.setChargingCrossbow(false);
    state_ = State::Uncharged;
    attackDelay_ = 0;
    chargeTicks_ = 0;
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    const auto target = mob_.getTarget();
    if (!target)
      return;
    const bool hasLos = mob_.sensing().hasLineOfSight(world, *target);
    if (hasLos)
      ++seeTime_;
    else
      seeTime_ = 0;
    const double dSq = mob_.distanceToSqr(*target);
    const bool outOfRange =
        (dSq > attackRadiusSqr_ || seeTime_ < 5) && attackDelay_ == 0;
    if (outOfRange) {
      --updatePathDelay_;
      if (updatePathDelay_ <= 0) {
        mob_.navigation().moveTo(world, *target,
                                 state_ == State::Uncharged ? speedModifier_
                                                            : speedModifier_ * 0.5);
        updatePathDelay_ = 4 + world.random.nextInt(7);
      }
    } else {
      updatePathDelay_ = 0;
      mob_.navigation().stop();
    }
    mob_.lookControl().setLookAt(*target, 30.0f, 30.0f);

    const auto hand = pillagerCrossbowHand(mob_);
    const auto &crossbow = mob_.getItemBySlot(hand);
    if (state_ == State::Uncharged) {
      if (isLoadedCrossbow(crossbow)) {
        state_ = State::ReadyToAttack;
      } else if (!outOfRange) {
        state_ = State::Charging;
        mob_.setChargingCrossbow(true);
        chargingHand_ = hand;
        const int level = std::clamp(
            crossbow.enchantmentLevel("minecraft:quick_charge"), 0, 5);
        chargeTime_ = std::max(1, 25 - level * 5);
        chargeTicks_ = chargeTime_;
      }
    } else if (state_ == State::Charging) {
      if (chargingHand_ != hand) {
        state_ = State::Uncharged;
        mob_.setChargingCrossbow(false);
      } else if (--chargeTicks_ <= 0) {
        ItemStack loaded = crossbow;
        ItemUseParams params{};
        params.findOrConsumeProjectile = [](bool) {
          return std::optional<ItemStack>{ItemStack(Items::ARROW, 1)};
        };
        releaseUsingItem(world, loaded, params, chargeTime_);
        mob_.setChargingCrossbow(false);
        if (isLoadedCrossbow(loaded)) {
          mob_.setItemSlot(hand, std::move(loaded));
          state_ = State::Charged;
          attackDelay_ = 20 + world.random.nextInt(20);
        } else {
          state_ = State::Uncharged;
        }
      }
    } else if (state_ == State::Charged) {
      if (--attackDelay_ <= 0)
        state_ = State::ReadyToAttack;
    } else if (state_ == State::ReadyToAttack && hasLos) {
      mob_.performRangedAttack(world, *target, 1.0f);
      state_ = State::Uncharged;
    }
  }

private:
  enum class State : std::uint8_t {
    Uncharged = 0,
    Charging,
    Charged,
    ReadyToAttack,
  };

  Pillager &mob_;
  double speedModifier_ = 1.0;
  float attackRadiusSqr_ = 64.0f;
  State state_ = State::Uncharged;
  int seeTime_ = 0;
  int attackDelay_ = 0;
  int chargeTicks_ = 0;
  int chargeTime_ = 0;
  EquipmentSlot chargingHand_ = EquipmentSlot::MainHand;
  int updatePathDelay_ = 0;
};

// ---------------------------------------------------------------------------
// Vindicator Goals
// ---------------------------------------------------------------------------

class VindicatorBreakDoorGoal final : public Goal {
public:
  explicit VindicatorBreakDoorGoal(Vindicator &mob) : mob_(mob) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    if (!mob_.hasActiveRaid() || !world.rules.mobGriefing)
      return false;
    if (world.difficulty != Difficulty::Normal &&
        world.difficulty != Difficulty::Hard) {
      return false;
    }
    if (world.random.nextInt(reducedTickDelay(10)) != 0)
      return false;
    return findDoorPos(world).has_value();
  }

  void start(World &world) override {
    mob_.noActionTime = 0;
    breakTime_ = 0;
    doorPos_ = findDoorPos(world).value_or(mob_.blockPosition());
  }

  bool canContinueToUse(World &world) override {
    return mob_.hasActiveRaid() && breakTime_ <= doorBreakTime(world) &&
           isWoodenDoorAt(world, doorPos_) &&
           mob_.distanceToSqr(Vec3{doorPos_.x + 0.5,
                                   static_cast<double>(doorPos_.y),
                                   doorPos_.z + 0.5}) < 4.0;
  }

  void stop(World &) override { breakTime_ = 0; }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    ++breakTime_;
    if (breakTime_ >= doorBreakTime(world) && isWoodenDoorAt(world, doorPos_)) {
      world.removeBlock(doorPos_, false);
      world.levelEvent(LevelEvents::SOUND_ZOMBIE_DOOR_CRASH, doorPos_, 0);
    }
  }

private:
  int doorBreakTime(const World &world) const noexcept {
    return world.difficulty == Difficulty::Hard ? 240 : 240;
  }

  std::optional<Pos> findDoorPos(World &world) const {
    const Pos base = mob_.blockPosition();
    for (const Pos p : {base, base.relative(Direction::North),
                        base.relative(Direction::South),
                        base.relative(Direction::East),
                        base.relative(Direction::West),
                        base.relative(Direction::Up)}) {
      if (isWoodenDoorAt(world, p))
        return p;
    }
    return std::nullopt;
  }

  Vindicator &mob_;
  Pos doorPos_{};
  int breakTime_ = 0;
};

class VindicatorJohnnyAttackGoal final : public NearestAttackableTargetGoal {
public:
  explicit VindicatorJohnnyAttackGoal(Vindicator &mob)
      : NearestAttackableTargetGoal(
            mob, TargetClass::Living, 0, true, true,
            [](const LivingEntity &e, World &) {
              return e.isAlive() && !e.isSpectator();
            }),
        vindicator_(mob) {}

  bool canUse(World &world) override {
    return vindicator_.isJohnny() && NearestAttackableTargetGoal::canUse(world);
  }

  void start(World &world) override {
    NearestAttackableTargetGoal::start(world);
    vindicator_.noActionTime = 0;
  }

private:
  Vindicator &vindicator_;
};

// ---------------------------------------------------------------------------
// Evoker Goals
// ---------------------------------------------------------------------------

class EvokerSummonSpellGoal final : public SpellcasterUseSpellGoal {
public:
  explicit EvokerSummonSpellGoal(Evoker &evoker)
      : SpellcasterUseSpellGoal(evoker), evoker_(evoker) {}

  bool canUse(World &world) override {
    if (!SpellcasterUseSpellGoal::canUse(world))
      return false;
    int vexes = 0;
    const Aabb area = evoker_.boundingBox().inflate(16.0);
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved())
        continue;
      if (ent->typeName() == "minecraft:vex" &&
          area.intersects(ent->boundingBox())) {
        ++vexes;
      }
    }
    return world.random.nextInt(8) + 1 > vexes;
  }

protected:
  int castingTime() const override { return 100; }
  int castingInterval() const override { return 340; }
  SpellcasterIllager::IllagerSpell spell() const override {
    return SpellcasterIllager::IllagerSpell::SummonVex;
  }

  void performSpellCasting(World &world) override {
    const Pos base = evoker_.blockPosition();
    for (int i = 0; i < 3; ++i) {
      const Pos spawnPos{
          base.x - 2 + world.random.nextInt(5),
          base.y + 1,
          base.z - 2 + world.random.nextInt(5),
      };
      auto vex = std::dynamic_pointer_cast<Vex>(
          createMob(world, "minecraft:vex"));
      if (!vex)
        continue;
      vex->setPos(spawnPos.x + 0.5, static_cast<double>(spawnPos.y),
                  spawnPos.z + 0.5);
      vex->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::MobSummoned);
      vex->setOwner(&evoker_);
      vex->setBoundOrigin(spawnPos);
      vex->setLimitedLife(20 * (30 + world.random.nextInt(90)));
      world.addEntity(vex);
      world.gameEvent(GameEventId::EntityPlace, vex->position,
                      GameEventContext::of(&evoker_));
    }
  }

private:
  Evoker &evoker_;
};

class EvokerAttackSpellGoal final : public SpellcasterUseSpellGoal {
public:
  explicit EvokerAttackSpellGoal(Evoker &evoker)
      : SpellcasterUseSpellGoal(evoker), evoker_(evoker) {}

protected:
  int castingTime() const override { return 40; }
  int castingInterval() const override { return 100; }
  SpellcasterIllager::IllagerSpell spell() const override {
    return SpellcasterIllager::IllagerSpell::Fangs;
  }

  void performSpellCasting(World &world) override {
    const auto target = evoker_.getTarget();
    if (!target)
      return;
    const double minY = std::min(target->position.y, evoker_.position.y);
    const double maxY = std::max(target->position.y, evoker_.position.y) + 1.0;
    const float angleTowards = static_cast<float>(
        std::atan2(target->position.z - evoker_.position.z,
                   target->position.x - evoker_.position.x));
    if (evoker_.distanceToSqr(*target) < 9.0) {
      for (int i = 0; i < 5; ++i) {
        const float angle = angleTowards + static_cast<float>(i) * 0.4f * static_cast<float>(kPi);
        spawnFangs(world, evoker_.position.x + std::cos(angle) * 1.5,
                   evoker_.position.z + std::sin(angle) * 1.5, minY, maxY,
                   angle, 0);
      }
      for (int i = 0; i < 8; ++i) {
        const float angle = angleTowards +
                            static_cast<float>(i) * 2.0f * static_cast<float>(kPi) / 8.0f +
                            static_cast<float>(2.0 * kPi / 5.0);
        spawnFangs(world, evoker_.position.x + std::cos(angle) * 2.5,
                   evoker_.position.z + std::sin(angle) * 2.5, minY, maxY,
                   angle, 3);
      }
    } else {
      for (int i = 0; i < 16; ++i) {
        const double reach = 1.25 * static_cast<double>(i + 1);
        spawnFangs(world, evoker_.position.x + std::cos(angleTowards) * reach,
                   evoker_.position.z + std::sin(angleTowards) * reach, minY,
                   maxY, angleTowards, i);
      }
    }
  }

private:
  void spawnFangs(World &world, double x, double z, double minY, double maxY,
                  float angle, int delayTicks) {
    Pos pos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(maxY)),
            static_cast<int>(std::floor(z))};
    bool success = false;
    double topOffset = 0.0;
    const int minFloor = static_cast<int>(std::floor(minY)) - 1;
    do {
      const Pos below = pos.relative(Direction::Down);
      const BlockState belowState = world.getBlock(below);
      if (faceSturdy(world, below, belowState, Direction::Up)) {
        const BlockState atState = world.getBlock(pos);
        if (!atState.isAir()) {
          const VoxelShape shape = collisionShape(world, pos, atState);
          for (const ShapeBox &box : shape)
            topOffset = std::max(topOffset, box.y1 / 16.0);
        }
        success = true;
        break;
      }
      pos = below;
    } while (pos.y >= minFloor);

    if (success) {
      const double y = static_cast<double>(pos.y) + topOffset;
      auto fangs = std::make_shared<EvokerFangs>(x, y, z, angle, delayTicks,
                                                 &evoker_);
      world.addEntity(std::move(fangs));
      world.gameEvent(GameEventId::EntityPlace, Vec3{x, y, z},
                      GameEventContext::of(&evoker_));
    }
  }

  Evoker &evoker_;
};

class EvokerWololoSpellGoal final : public SpellcasterUseSpellGoal {
public:
  explicit EvokerWololoSpellGoal(Evoker &evoker)
      : SpellcasterUseSpellGoal(evoker), evoker_(evoker) {}

  bool canUse(World &world) override {
    if (evoker_.getTarget() || evoker_.isCastingSpell() ||
        evoker_.tickCount < nextAttackTickCount_ || !world.rules.mobGriefing) {
      return false;
    }
    const Aabb area = evoker_.boundingBox().inflate(16.0, 4.0, 16.0);
    std::vector<std::shared_ptr<Sheep>> blues;
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved())
        continue;
      if (auto s = std::dynamic_pointer_cast<Sheep>(ent)) {
        if (s->color() == 11 && area.intersects(s->boundingBox()) &&
            wololoTargeting_.test(world, &evoker_, *s)) {
          blues.push_back(std::move(s));
        }
      }
    }
    if (blues.empty())
      return false;
    evoker_.setWololoTarget(
        blues[static_cast<std::size_t>(world.random.nextInt(static_cast<int>(blues.size())))]);
    return true;
  }

  bool canContinueToUse(World &) override {
    return evoker_.wololoTarget() != nullptr && attackWarmupDelay_ > 0;
  }

  void stop(World &world) override {
    SpellcasterUseSpellGoal::stop(world);
    evoker_.setWololoTarget(nullptr);
  }

protected:
  int castWarmupTime() const override { return 40; }
  int castingTime() const override { return 60; }
  int castingInterval() const override { return 140; }
  SpellcasterIllager::IllagerSpell spell() const override {
    return SpellcasterIllager::IllagerSpell::Wololo;
  }

  void performSpellCasting(World &) override {
    if (Sheep *sheep = evoker_.wololoTarget(); sheep && sheep->isAlive()) {
      sheep->setColor(14); // Red
    }
  }

private:
  Evoker &evoker_;
  TargetingConditions wololoTargeting_ =
      TargetingConditions::forNonCombat().setRange(16.0);
};

// ---------------------------------------------------------------------------
// Vex MoveControl & Goals
// ---------------------------------------------------------------------------

class VexMoveControl final : public MoveControl {
public:
  explicit VexMoveControl(Vex &vex) : MoveControl(vex), vex_(vex) {}

  void tick(World &) override {
    if (operation_ != Operation::MoveTo)
      return;
    const Vec3 delta{wantedX_ - vex_.position.x, wantedY_ - vex_.position.y,
                     wantedZ_ - vex_.position.z};
    const double len = delta.length();
    const Aabb bb = vex_.boundingBox();
    const double bbSize =
        ((bb.maxX - bb.minX) + (bb.maxY - bb.minY) + (bb.maxZ - bb.minZ)) / 3.0;
    if (len < bbSize) {
      operation_ = Operation::Wait;
      vex_.deltaMovement = vex_.deltaMovement * 0.5;
      return;
    }
    vex_.deltaMovement =
        vex_.deltaMovement + delta * (speedModifier_ * 0.05 / len);
    const auto target = vex_.getTarget();
    if (!target) {
      vex_.yaw = -static_cast<float>(
                     std::atan2(vex_.deltaMovement.x, vex_.deltaMovement.z)) *
                 kRadToDeg;
    } else {
      const double tx = target->position.x - vex_.position.x;
      const double tz = target->position.z - vex_.position.z;
      vex_.yaw = -static_cast<float>(std::atan2(tx, tz)) * kRadToDeg;
    }
    vex_.yBodyRot = vex_.yaw;
  }

private:
  Vex &vex_;
};

class VexChargeAttackGoal final : public Goal {
public:
  explicit VexChargeAttackGoal(Vex &vex) : vex_(vex) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    const auto target = vex_.getTarget();
    return target && target->isAlive() && !vex_.moveControl().hasWanted() &&
           world.random.nextInt(reducedTickDelay(7)) == 0 &&
           vex_.distanceToSqr(*target) > 4.0;
  }

  bool canContinueToUse(World &) override {
    const auto target = vex_.getTarget();
    return vex_.moveControl().hasWanted() && vex_.isCharging() && target &&
           target->isAlive();
  }

  void start(World &) override {
    if (const auto target = vex_.getTarget()) {
      const Vec3 eye = target->eyePosition();
      vex_.moveControl().setWantedPosition(eye.x, eye.y, eye.z, 1.0);
    }
    vex_.setCharging(true);
  }

  void stop(World &) override { vex_.setCharging(false); }
  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    const auto target = vex_.getTarget();
    if (!target)
      return;
    if (vex_.boundingBox().intersects(target->boundingBox())) {
      vex_.doHurtTarget(world, *target);
      vex_.setCharging(false);
    } else if (vex_.distanceToSqr(*target) < 9.0) {
      const Vec3 eye = target->eyePosition();
      vex_.moveControl().setWantedPosition(eye.x, eye.y, eye.z, 1.0);
    }
  }

private:
  Vex &vex_;
};

class VexRandomMoveGoal final : public Goal {
public:
  explicit VexRandomMoveGoal(Vex &vex) : vex_(vex) {
    setFlags(Goal::Flag::Move);
  }

  bool canUse(World &world) override {
    return !vex_.moveControl().hasWanted() &&
           world.random.nextInt(reducedTickDelay(7)) == 0;
  }

  void tick(World &world) override {
    const Pos origin = vex_.boundOrigin().value_or(vex_.blockPosition());
    for (int attempt = 0; attempt < 3; ++attempt) {
      const Pos testPos{
          origin.x + world.random.nextInt(15) - 7,
          origin.y + world.random.nextInt(11) - 5,
          origin.z + world.random.nextInt(15) - 7,
      };
      if (world.getBlock(testPos).isAir()) {
        vex_.moveControl().setWantedPosition(testPos.x + 0.5, testPos.y + 0.5,
                                             testPos.z + 0.5, 0.25);
        if (!vex_.getTarget()) {
          vex_.lookControl().setLookAt(testPos.x + 0.5, testPos.y + 0.5,
                                       testPos.z + 0.5, 180.0f, 20.0f);
        }
        break;
      }
    }
  }

private:
  Vex &vex_;
};

class VexCopyOwnerTargetGoal final : public TargetGoal {
public:
  explicit VexCopyOwnerTargetGoal(Vex &vex)
      : TargetGoal(vex, false), vex_(vex) {}

  bool canUse(World &world) override {
    Mob *owner = vex_.getOwner(world);
    if (!owner)
      return false;
    const auto ownerTarget = owner->getTarget();
    if (!ownerTarget)
      return false;
    const TargetingConditions cond =
        TargetingConditions::forNonCombat()
            .ignoreLineOfSight()
            .ignoreInvisibilityTesting();
    return canAttack(world, ownerTarget.get(), cond);
  }

  void start(World &world) override {
    Mob *owner = vex_.getOwner(world);
    vex_.setTarget(owner ? owner->getTarget() : nullptr);
    TargetGoal::start(world);
  }

private:
  Vex &vex_;
};

// ---------------------------------------------------------------------------
// Illusioner Spell Goals
// ---------------------------------------------------------------------------

class IllusionerMirrorSpellGoal final : public SpellcasterUseSpellGoal {
public:
  explicit IllusionerMirrorSpellGoal(Illusioner &mob)
      : SpellcasterUseSpellGoal(mob), illusioner_(mob) {}

  bool canUse(World &world) override {
    return SpellcasterUseSpellGoal::canUse(world) &&
           !illusioner_.hasEffect(MobEffectId::Invisibility);
  }

protected:
  int castingTime() const override { return 20; }
  int castingInterval() const override { return 340; }
  SpellcasterIllager::IllagerSpell spell() const override {
    return SpellcasterIllager::IllagerSpell::Disappear;
  }
  void performSpellCasting(World &) override {
    illusioner_.addEffect(MobEffectInstance{MobEffectId::Invisibility, 1200, 0},
                          &illusioner_);
  }

private:
  Illusioner &illusioner_;
};

class IllusionerBlindnessSpellGoal final : public SpellcasterUseSpellGoal {
public:
  explicit IllusionerBlindnessSpellGoal(Illusioner &mob)
      : SpellcasterUseSpellGoal(mob), illusioner_(mob) {}

  bool canUse(World &world) override {
    if (!SpellcasterUseSpellGoal::canUse(world))
      return false;
    const auto target = illusioner_.getTarget();
    if (!target || target->id == lastTargetId_)
      return false;
    return world.currentDifficultyAt(illusioner_.blockPosition())
        .isHarderThan(static_cast<float>(Difficulty::Normal));
  }

  void start(World &world) override {
    SpellcasterUseSpellGoal::start(world);
    if (const auto target = illusioner_.getTarget())
      lastTargetId_ = target->id;
  }

protected:
  int castingTime() const override { return 20; }
  int castingInterval() const override { return 180; }
  SpellcasterIllager::IllagerSpell spell() const override {
    return SpellcasterIllager::IllagerSpell::Blindness;
  }
  void performSpellCasting(World &) override {
    if (const auto target = illusioner_.getTarget()) {
      target->addEffect(MobEffectInstance{MobEffectId::Blindness, 400, 0},
                        &illusioner_);
    }
  }

private:
  Illusioner &illusioner_;
  int lastTargetId_ = 0;
};

} // namespace

// ===========================================================================
// EvokerFangs
// ===========================================================================

EvokerFangs::EvokerFangs(std::string_view typeId) : Entity(std::string(typeId)) {}

EvokerFangs::EvokerFangs(double x, double y, double z, float rotationRadians,
                         int warmupDelayTicks, LivingEntity *owner)
    : Entity("minecraft:evoker_fangs"), warmupDelayTicks_(warmupDelayTicks) {
  setOwner(owner);
  yaw = rotationRadians * kRadToDeg;
  setPos(x, y, z);
}

void EvokerFangs::setOwner(const LivingEntity *owner) {
  if (owner) {
    ownerId_ = owner->id;
    ownerUuid_ = owner->uuid;
  } else {
    ownerId_ = 0;
    ownerUuid_ = {};
  }
}

LivingEntity *EvokerFangs::getOwner(World &world) const {
  if (ownerId_ != 0) {
    for (const auto &ent : world.entities) {
      if (ent && ent->id == ownerId_ && !ent->isRemoved())
        return dynamic_cast<LivingEntity *>(ent.get());
    }
  }
  if (ownerUuid_ != std::array<std::int32_t, 4>{}) {
    for (const auto &ent : world.entities) {
      if (ent && ent->uuid == ownerUuid_ && !ent->isRemoved())
        return dynamic_cast<LivingEntity *>(ent.get());
    }
  }
  return nullptr;
}

void EvokerFangs::dealDamageTo(World &world, LivingEntity &target) {
  LivingEntity *owner = getOwner(world);
  if (!target.isAlive() || target.isSpectator() || &target == owner)
    return;
  if (!owner) {
    target.hurtServer(world, DamageSource::fromKind(DamageKind::Magic), 6.0f);
    return;
  }
  if (owner->isAlliedTo(&target))
    return;
  const DamageSource src =
      DamageSource::fromKind(DamageKind::IndirectMagic, owner, this);
  target.hurtServer(world, src, 6.0f);
}

void EvokerFangs::tick(World &world) {
  baseTick(world);
  if (--warmupDelayTicks_ < 0) {
    if (warmupDelayTicks_ == -8) {
      const Aabb hitBox = boundingBox().inflate(0.2, 0.0, 0.2);
      std::vector<std::shared_ptr<LivingEntity>> victims;
      for (const auto &ent : world.entities) {
        if (!ent || ent->isRemoved())
          continue;
        if (auto le = std::dynamic_pointer_cast<LivingEntity>(ent);
            le && hitBox.intersects(le->boundingBox())) {
          victims.push_back(std::move(le));
        }
      }
      for (const auto &v : victims)
        dealDamageTo(world, *v);
    }
    if (!sentSpikeEvent_) {
      world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
      sentSpikeEvent_ = true;
    }
    if (--lifeTicks_ < 0)
      discard();
  }
}

void EvokerFangs::addAdditionalSaveData(nbt::Tag &compound) const {
  entity_nbt::addTag(compound, "Warmup",
                     entity_nbt::intTag(3, warmupDelayTicks_));
  if (ownerUuid_ != std::array<std::int32_t, 4>{}) {
    entity_nbt::addTag(compound, "Owner",
                       entity_nbt::makeIntArray({ownerUuid_[0], ownerUuid_[1],
                                                 ownerUuid_[2], ownerUuid_[3]}));
  }
}

void EvokerFangs::readAdditionalSaveData(const nbt::Tag &compound) {
  if (auto w = entity_nbt::integerField(compound, "Warmup"))
    warmupDelayTicks_ = static_cast<int>(*w);
  if (const nbt::Tag *ow = entity_nbt::field(compound, "Owner");
      ow && ow->isIntArray() && ow->asInts().size() == 4) {
    const auto &ints = ow->asInts();
    ownerUuid_ =
        std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
    ownerId_ = 0;
  }
}

bool EvokerFangs::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Warmup" || name == "Owner";
}

// ===========================================================================
// PatrollingMonster
// ===========================================================================

PatrollingMonster::PatrollingMonster(std::string_view typeId)
    : Monster(typeId) {}

void PatrollingMonster::registerGoals() {
  goalSelector().addGoal(
      4, std::make_unique<LongDistancePatrolGoal>(*this, 0.7, 0.595));
}

void PatrollingMonster::findPatrolTarget(Random &random) {
  const Pos bp = blockPosition();
  patrolTarget_ =
      Pos{bp.x - 500 + random.nextInt(1000), bp.y,
          bp.z - 500 + random.nextInt(1000)};
  patrolling_ = true;
}

SpawnGroupData PatrollingMonster::finalizeSpawn(World &world,
                                                SpawnGroupData groupData,
                                                EntitySpawnReason reason) {
  if (reason != EntitySpawnReason::Patrol &&
      reason != EntitySpawnReason::Event &&
      reason != EntitySpawnReason::Structure &&
      world.random.nextFloat() < 0.06f && canBeLeader()) {
    patrolLeader_ = true;
  }
  if (patrolLeader_) {
    setItemSlot(EquipmentSlot::Head, Raid::getOminousBannerInstance());
    setDropChance(EquipmentSlot::Head, 2.0f);
  }
  if (reason == EntitySpawnReason::Patrol)
    patrolling_ = true;
  return Monster::finalizeSpawn(world, groupData, reason);
}

void PatrollingMonster::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  if (patrolTarget_.has_value()) {
    entity_nbt::addTag(compound, "patrol_target",
                       entity_nbt::makeIntArray({patrolTarget_->x,
                                                 patrolTarget_->y,
                                                 patrolTarget_->z}));
  }
  entity_nbt::addTag(compound, "PatrolLeader",
                     entity_nbt::intTag(1, patrolLeader_ ? 1 : 0));
  entity_nbt::addTag(compound, "Patrolling",
                     entity_nbt::intTag(1, patrolling_ ? 1 : 0));
}

void PatrollingMonster::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  if (const nbt::Tag *pt = entity_nbt::field(compound, "patrol_target");
      pt && pt->isIntArray() && pt->asInts().size() == 3) {
    const auto &ints = pt->asInts();
    patrolTarget_ = Pos{ints[0], ints[1], ints[2]};
  } else {
    patrolTarget_.reset();
  }
  patrolLeader_ =
      entity_nbt::integerField(compound, "PatrolLeader").value_or(0) != 0;
  patrolling_ =
      entity_nbt::integerField(compound, "Patrolling").value_or(0) != 0;
}

bool PatrollingMonster::isAllowedAdditionalSaveField(
    std::string_view name) const {
  return name == "patrol_target" || name == "PatrolLeader" ||
         name == "Patrolling" || Monster::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Raider
// ===========================================================================

Raider::Raider(std::string_view typeId) : PatrollingMonster(typeId) {
  entityData_.define(kDataCelebratingId, EntityDataSerializer::Boolean, false);
}

void Raider::registerGoals() {
  PatrollingMonster::registerGoals();
  goalSelector().addGoal(1, std::make_unique<ObtainRaidLeaderBannerGoal>(*this));
  goalSelector().addGoal(3, std::make_unique<PathfindToRaidGoal>(*this));
  goalSelector().addGoal(
      4, std::make_unique<RaiderMoveThroughVillageGoal>(*this, 1.05, 1));
  goalSelector().addGoal(5, std::make_unique<RaiderCelebrationGoal>(*this));
}

void Raider::setCurrentRaid(Raid *raid) noexcept {
  if (!raid) {
    raidWeak_.reset();
    return;
  }
  raidWeak_ = raid->weak_from_this();
}

void Raider::setCurrentRaid(const std::shared_ptr<Raid> &raid) noexcept {
  raidWeak_ = raid;
}

void Raider::clearCurrentRaid() noexcept { raidWeak_.reset(); }

bool Raider::isBoundToRaid(const Raid *raid) const noexcept {
  if (!raid)
    return false;
  auto sp = raidWeak_.lock();
  return sp && sp.get() == raid;
}

std::shared_ptr<Raid> Raider::currentRaidShared() const noexcept {
  auto sp = raidWeak_.lock();
  if (!sp || sp->isStopped())
    return nullptr;
  return sp;
}

Raid *Raider::currentRaid() const noexcept {
  auto sp = raidWeak_.lock();
  return (sp && !sp->isStopped()) ? sp.get() : nullptr;
}

bool Raider::hasRaid() const noexcept {
  return currentRaid() != nullptr || diedInsideRaid_;
}

bool Raider::hasRaid(const World &world) const {
  return currentRaid() != nullptr || world.getRaidAt(blockPosition()) != nullptr;
}

bool Raider::hasActiveRaid() const {
  Raid *raid = currentRaid();
  return raid != nullptr && raid->isActive();
}

bool Raider::isCaptain() const {
  return isPatrolLeader() &&
         Raid::isOminousBanner(getItemBySlot(EquipmentSlot::Head));
}

void Raider::aiStep(World &world) {
  if (pendingRaidId_ > 0 && !currentRaid()) {
    if (auto resolved = world.raids().getShared(pendingRaidId_)) {
      setCurrentRaid(resolved);
      if (auto self = std::dynamic_pointer_cast<Raider>(
              weak_from_this().lock())) {
        resolved->addWaveMob(world, wave_, self, false);
        if (isPatrolLeader())
          resolved->setLeader(wave_, self);
      }
    }
    pendingRaidId_ = 0;
  }

  if (isAlive()) {
    if (canJoinRaid_) {
      if (!currentRaid()) {
        if (world.gameTime() % 20 == 0) {
          if (Raid *nearby = world.getRaidAt(blockPosition());
              nearby && Raids::canJoinRaid(*this)) {
            if (auto self = std::dynamic_pointer_cast<Raider>(
                    weak_from_this().lock())) {
              nearby->joinRaid(world, nearby->groupsSpawned(), self,
                               std::nullopt, true);
            }
          }
        }
      } else if (const auto t = getTarget()) {
        if (t->isPlayer() || t->typeName() == "minecraft:iron_golem")
          noActionTime = 0;
      }
    }
  }
  PatrollingMonster::aiStep(world);
}

bool Raider::hurtServer(World &world, const DamageSource &source, float amount) {
  if (auto raidSp = currentRaidShared()) {
    if (raidSp->isActive())
      raidSp->updateBossbar();
  }
  return PatrollingMonster::hurtServer(world, source, amount);
}

void Raider::die(World &world, const DamageSource &source) {
  auto raidSp = currentRaidShared();
  diedInsideRaid_ =
      (raidSp != nullptr || world.getRaidAt(blockPosition()) != nullptr);
  if (raidSp) {
    if (isPatrolLeader())
      raidSp->removeLeader(wave_);
    if (source.causingEntity && source.causingEntity->isPlayer())
      raidSp->addHeroOfTheVillage(*source.causingEntity);
    raidSp->removeFromRaid(world, *this, false);
  }
  PatrollingMonster::die(world, source);
}

void Raider::pickUpItem(World &world, ItemEntity &itemEntity) {
  if (!pickUpBanner(world, itemEntity))
    PatrollingMonster::pickUpItem(world, itemEntity);
}

bool Raider::pickUpBanner(World &world, ItemEntity &banner) {
  const auto raid = currentRaidShared();
  if (!raid || !raid->isActive() || !canBeLeader() || banner.isRemoved() ||
      !Raid::isOminousBanner(banner.item)) {
    return false;
  }
  if (const auto leader = raid->getLeader(wave_); leader && leader->isAlive())
    return false;
  auto self = std::dynamic_pointer_cast<Raider>(weak_from_this().lock());
  if (!self)
    return false;

  constexpr auto slot = EquipmentSlot::Head;
  const ItemStack &current = getItemBySlot(slot);
  if (!current.empty() &&
      std::max(world.random.nextFloat() - 0.1f, 0.0f) < dropChance(slot)) {
    spawnAtLocation(world, current);
  }
  banner.notifyPickup(world, *this);
  const ItemStack stack = banner.item;
  if (world.observers().entityTakenObserver)
    world.observers().entityTakenObserver(id, banner.id, stack.count);
  banner.discard();
  raid->setLeader(wave_, self);
  setItemSlot(slot, stack);
  setPatrolLeader(true);
  return true;
}

void Raider::dropCustomDeathLoot(World &world, const DamageSource &source,
                                 bool killedByPlayer) {
  if (isPatrolLeader() && dropChance(EquipmentSlot::Head) > 1.0f) {
    const ItemStack &head = getItemBySlot(EquipmentSlot::Head);
    if (Raid::isOminousBanner(head)) {
      auto bannerDrop = std::make_shared<ItemEntity>(world, position, head);
      bannerDrop->pickupDelay = 10;
      world.addEntity(std::move(bannerDrop));
      setItemSlot(EquipmentSlot::Head, ItemStack{});
    }
  }
  PatrollingMonster::dropCustomDeathLoot(world, source, killedByPlayer);
  // 26.1 Pillager 队长掉落由 `entities/pillager.json` 经 `RaiderPredicate` 触发；
  // 其余袭击者若作为世界外巡逻队长被玩家击杀，同样遵循 26.1 队长掉落不祥之瓶（0..4）。
  if (isCaptain() && !hasRaid() && killedByPlayer &&
      typeName() != "minecraft:pillager") {
    ItemComponentData comp;
    comp.setExtra(ComponentId::OminousBottleAmplifier,
                  nbt::Tag::makeInt(world.random.nextInt(5)));
    auto bottle = std::make_shared<ItemEntity>(
        world, position,
        withItemComponents(ItemStack(Items::OMINOUS_BOTTLE, 1),
                           std::move(comp)));
    bottle->pickupDelay = 10;
    world.addEntity(std::move(bottle));
  }
}

void Raider::syncDataFields() {
  PatrollingMonster::syncDataFields();
  entityData_.set(kDataCelebratingId, isCelebrating());
}

SpawnGroupData Raider::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  setCanJoinRaid(typeName() != "minecraft:witch" ||
                 reason != EntitySpawnReason::Natural);
  return PatrollingMonster::finalizeSpawn(world, groupData, reason);
}

void Raider::addAdditionalSaveData(nbt::Tag &compound) const {
  PatrollingMonster::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Wave", entity_nbt::intTag(3, wave_));
  entity_nbt::addTag(compound, "CanJoinRaid",
                     entity_nbt::intTag(1, canJoinRaid_ ? 1 : 0));
  if (Raid *raid = currentRaid()) {
    if (lastWorld_) {
      if (const auto id = lastWorld_->raids().getId(raid); id.has_value())
        entity_nbt::addTag(compound, "RaidId", entity_nbt::intTag(3, *id));
    }
  } else if (pendingRaidId_ > 0) {
    entity_nbt::addTag(compound, "RaidId",
                       entity_nbt::intTag(3, pendingRaidId_));
  }
}

void Raider::readAdditionalSaveData(const nbt::Tag &compound) {
  PatrollingMonster::readAdditionalSaveData(compound);
  if (auto w = entity_nbt::integerField(compound, "Wave"))
    wave_ = static_cast<int>(*w);
  canJoinRaid_ =
      entity_nbt::integerField(compound, "CanJoinRaid").value_or(0) != 0;
  if (auto rid = entity_nbt::integerField(compound, "RaidId"))
    pendingRaidId_ = static_cast<int>(*rid);
}

bool Raider::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Wave" || name == "CanJoinRaid" || name == "RaidId" ||
         PatrollingMonster::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// AbstractIllager
// ===========================================================================

AbstractIllager::AbstractIllager(std::string_view typeId) : Raider(typeId) {}

bool AbstractIllager::canAttack(const LivingEntity &target) const {
  if (dynamic_cast<const AbstractVillager *>(&target) && target.isBaby())
    return false;
  return Raider::canAttack(target);
}

bool AbstractIllager::considersEntityAsAlly(const Entity &other) const {
  if (Raider::considersEntityAsAlly(other))
    return true;
  return tagBundle().hasTag(other.typeName(), EntityTypeTag::IllagerFriends);
}

// ===========================================================================
// SpellcasterIllager
// ===========================================================================

SpellcasterIllager::SpellcasterIllager(std::string_view typeId)
    : AbstractIllager(typeId) {
  entityData_.define(kDataSpellCastingId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(0));
}

AbstractIllager::IllagerArmPose SpellcasterIllager::armPose() const {
  if (isCastingSpell())
    return IllagerArmPose::Spellcasting;
  return isCelebrating() ? IllagerArmPose::Celebrating : IllagerArmPose::Crossed;
}

void SpellcasterIllager::setIsCastingSpell(IllagerSpell spell) {
  currentSpell_ = spell;
  entityData_.set(kDataSpellCastingId, static_cast<std::int8_t>(spell));
}

void SpellcasterIllager::customServerAiStep(World &world) {
  AbstractIllager::customServerAiStep(world);
  if (spellCastingTickCount_ > 0)
    --spellCastingTickCount_;
}

void SpellcasterIllager::syncDataFields() {
  AbstractIllager::syncDataFields();
  entityData_.set(kDataSpellCastingId, static_cast<std::int8_t>(currentSpell_));
}

void SpellcasterIllager::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractIllager::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "SpellTicks",
                     entity_nbt::intTag(3, spellCastingTickCount_));
}

void SpellcasterIllager::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractIllager::readAdditionalSaveData(compound);
  if (auto st = entity_nbt::integerField(compound, "SpellTicks"))
    spellCastingTickCount_ = static_cast<int>(*st);
}

bool SpellcasterIllager::isAllowedAdditionalSaveField(
    std::string_view name) const {
  return name == "SpellTicks" ||
         AbstractIllager::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Pillager
// ===========================================================================

Pillager::Pillager(std::string_view typeId) : AbstractIllager(typeId) {
  entityData_.define(kDataIsChargingCrossbowId, EntityDataSerializer::Boolean,
                     false);
  setCanPickUpLoot(true);
}

void Pillager::registerGoals() {
  AbstractIllager::registerGoals();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      1, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Creaking},
             8.0f, 1.0, 1.2));
  goalSelector().addGoal(2, std::make_unique<HoldGroundAttackGoal>(*this, 10.0f));
  goalSelector().addGoal(
      3, std::make_unique<PillagerCrossbowAttackGoal>(*this, 1.0, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(9, std::make_unique<LookAtPlayerGoal>(*this, 15.0f));
  addIllagerStandardTargets(*this);
}

AbstractIllager::IllagerArmPose Pillager::armPose() const {
  if (isChargingCrossbow())
    return IllagerArmPose::CrossbowCharge;
  if (getItemBySlot(pillagerCrossbowHand(*this)).is(Items::CROSSBOW))
    return IllagerArmPose::CrossbowHold;
  return isAggressive() ? IllagerArmPose::Attacking : IllagerArmPose::Neutral;
}

bool Pillager::addToInventory(const ItemStack &stack) {
  if (stack.empty())
    return false;
  for (ItemStack &slot : inventory_) {
    if (slot.empty()) {
      slot = stack;
      return true;
    }
  }
  return false;
}

void Pillager::performRangedAttack(World &world, LivingEntity &target,
                                   float) {
  noActionTime = 0;
  const auto hand = pillagerCrossbowHand(*this);
  ItemStack crossbow = getItemBySlot(hand);
  if (!isLoadedCrossbow(crossbow))
    return;

  ItemComponentData components = *crossbow.components;
  ItemStackList projectiles;
  if (auto *cp = components.getMut<ComponentId::ChargedProjectiles>()) {
    projectiles = std::move(*cp);
    components.clear(ComponentId::ChargedProjectiles);
  }
  crossbow = withItemComponents(std::move(crossbow), std::move(components));
  const std::size_t count = projectiles.size();
  const float spread = crossbow.enchantmentLevel("minecraft:multishot") > 0
                           ? 10.0f : 0.0f;
  const float step = count > 1 ? spread * 2.0f / static_cast<float>(count - 1)
                               : 0.0f;
  const float angleOffset = (count % 2 == 0) ? step * 0.5f : 0.0f;
  const auto pierce = static_cast<std::uint8_t>(
      std::clamp(crossbow.enchantmentLevel("minecraft:piercing"), 0, 255));
  const double dx = target.position.x - position.x;
  const double dz = target.position.z - position.z;
  const double horizontalDistance = std::hypot(dx, dz);
  const float inaccuracy =
      static_cast<float>(14 - static_cast<int>(world.difficulty) * 4);
  for (std::size_t i = 0; i < count && !crossbow.empty(); ++i) {
    const auto &ammo = projectiles[i];
    if (ammo.empty())
      continue;
    const bool rocket = ammo.is(Items::FIREWORK_ROCKET);
    const Vec3 origin = eyePosition() - Vec3{0.0, rocket ? 0.15 : 0.1, 0.0};
    const double dy = target.position.y + target.dimensions().height / 3.0 -
                      origin.y + horizontalDistance * 0.2f;
    const Vec3 aim = Vec3{dx, dy, dz}.normalize();
    const Vec3 right = horizontalDistance > 1.0e-6
                           ? Vec3{dz, 0.0, -dx}.normalize()
                           : Vec3{std::cos(yaw * kDegToRad), 0.0,
                                  std::sin(yaw * kDegToRad)};
    const float sign = i % 2 == 0 ? 1.0f : -1.0f;
    const double angle =
        (angleOffset + sign * static_cast<float>((i + 1) / 2) * step) *
        kDegToRad;
    const Vec3 direction = aim * std::cos(angle) + right * std::sin(angle);
    std::shared_ptr<Projectile> projectile;
    if (rocket) {
      projectile = std::make_shared<FireworkRocketEntity>(world, origin, ammo,
                                                          this, true);
    } else {
      std::shared_ptr<AbstractArrow> arrow;
      if (ammo.is(Items::SPECTRAL_ARROW))
        arrow = std::make_shared<SpectralArrow>();
      else
        arrow = std::make_shared<Arrow>();
      arrow->setPickupItemStack(ammo);
      arrow->setFiredFromWeapon(crossbow);
      arrow->setPierceLevel(pierce);
      arrow->pickup = AbstractArrow::Pickup::Disallowed;
      projectile = std::move(arrow);
    }
    projectile->setOwner(this);
    projectile->setPos(origin);
    projectile->shoot(world, direction.x, direction.y, direction.z, 1.6f,
                      inaccuracy);
    world.addEntity(std::move(projectile));
    const float soundPitch = i == 0 ? 1.0f :
        1.0f / (world.random.nextFloat() * 0.5f + 1.8f) +
            (i % 2 == 1 ? 0.63f : 0.43f);
    world.playEntitySound("minecraft:item.crossbow.shoot", SoundSource::Hostile,
                          *this, 1.0f, soundPitch);
    if (crossbow.hurtAndBreak(rocket ? 3 : 1, false, &world.random))
      broadcastBreakEvent(world, hand);
  }
  setItemSlot(hand, std::move(crossbow));
}

SpawnGroupData Pillager::finalizeSpawn(World &world, SpawnGroupData groupData,
                                     EntitySpawnReason reason) {
  ItemStack crossbow(Items::CROSSBOW, 1);
  if (world.random.nextInt(300) == 0)
    crossbow = makeEnchantedItem(Items::CROSSBOW, "minecraft:piercing", 1);
  setItemSlot(EquipmentSlot::MainHand, std::move(crossbow));
  return AbstractIllager::finalizeSpawn(world, groupData, reason);
}

void Pillager::applyRaidBuffs(World &world, int wave, bool always) {
  (void)always;
  if (Raid *raid = currentRaid();
      raid && world.random.nextFloat() <= raid->getEnchantOdds()) {
    if (wave > Raid::getNumGroups(Difficulty::Normal)) {
      setItemSlot(EquipmentSlot::MainHand,
                  makeEnchantedItem(Items::CROSSBOW, "minecraft:quick_charge", 2));
    } else if (wave > Raid::getNumGroups(Difficulty::Easy)) {
      setItemSlot(EquipmentSlot::MainHand,
                  makeEnchantedItem(Items::CROSSBOW, "minecraft:quick_charge", 1));
    }
  }
}

void Pillager::syncDataFields() {
  AbstractIllager::syncDataFields();
  entityData_.set(kDataIsChargingCrossbowId, isChargingCrossbow());
}

void Pillager::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractIllager::addAdditionalSaveData(compound);
  nbt::Tag list = nbt::Tag::makeList(10);
  auto &items = list.asList();
  for (std::size_t i = 0; i < inventory_.size(); ++i) {
    if (inventory_[i].empty())
      continue;
    nbt::Tag entry = entity_nbt::encodeItemStackTag(inventory_[i]);
    entry.put("Slot", nbt::Tag::makeByte(static_cast<std::int8_t>(i)));
    items.push_back(std::move(entry));
  }
  entity_nbt::addTag(compound, "Inventory", std::move(list));
}

void Pillager::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractIllager::readAdditionalSaveData(compound);
  inventory_.fill(ItemStack{});
  if (const nbt::Tag *inv = entity_nbt::field(compound, "Inventory");
      inv && inv->isList()) {
    for (const nbt::Tag &entry : inv->asList()) {
      if (!entry.isCompound())
        continue;
      int slot = 0;
      if (const nbt::Tag *s = entry.get("Slot"); s && s->isInteger()) {
        slot = static_cast<int>(s->asNumber());
      } else {
        while (slot < static_cast<int>(kInventorySize) &&
               !inventory_[static_cast<std::size_t>(slot)].empty()) {
          ++slot;
        }
      }
      if (slot < 0 || slot >= static_cast<int>(kInventorySize))
        continue;
      ItemStack parsed;
      if (entity_nbt::decodeItemStackTag(entry, parsed))
        inventory_[static_cast<std::size_t>(slot)] = std::move(parsed);
    }
  }
  setCanPickUpLoot(true);
}

bool Pillager::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Inventory" ||
         AbstractIllager::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Vindicator
// ===========================================================================

Vindicator::Vindicator(std::string_view typeId) : AbstractIllager(typeId) {}

void Vindicator::registerGoals() {
  AbstractIllager::registerGoals();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      1, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Creaking},
             8.0f, 1.0, 1.2));
  goalSelector().addGoal(2, std::make_unique<VindicatorBreakDoorGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<HoldGroundAttackGoal>(*this, 10.0f));
  goalSelector().addGoal(5, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(8, std::make_unique<RandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(9, std::make_unique<LookAtPlayerGoal>(*this, 3.0f));
  addIllagerStandardTargets(*this);
  targetSelector().addGoal(
      4, std::make_unique<VindicatorJohnnyAttackGoal>(*this));
}

void Vindicator::setCustomName(std::optional<std::string> name) {
  AbstractIllager::setCustomName(name);
  if (!isJohnny_ && name.has_value() && *name == "Johnny")
    isJohnny_ = true;
}

AbstractIllager::IllagerArmPose Vindicator::armPose() const {
  if (isAggressive())
    return IllagerArmPose::Attacking;
  return isCelebrating() ? IllagerArmPose::Celebrating : IllagerArmPose::Crossed;
}

void Vindicator::customServerAiStep(World &world) {
  if (!isNoAi())
    navigation().setCanOpenDoors(world.isRaided(blockPosition()));
  AbstractIllager::customServerAiStep(world);
}

SpawnGroupData Vindicator::finalizeSpawn(World &world, SpawnGroupData groupData,
                                       EntitySpawnReason reason) {
  SpawnGroupData out = AbstractIllager::finalizeSpawn(world, groupData, reason);
  navigation().setCanOpenDoors(true);
  if (!currentRaid())
    setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::IRON_AXE, 1));
  return out;
}

void Vindicator::applyRaidBuffs(World &world, int wave, bool always) {
  (void)always;
  ItemStack axe(Items::IRON_AXE, 1);
  if (Raid *raid = currentRaid();
      raid && world.random.nextFloat() <= raid->getEnchantOdds()) {
    const int lvl = wave > Raid::getNumGroups(Difficulty::Normal) ? 2 : 1;
    axe = makeEnchantedItem(Items::IRON_AXE, "minecraft:sharpness", lvl);
  }
  setItemSlot(EquipmentSlot::MainHand, std::move(axe));
}

void Vindicator::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractIllager::addAdditionalSaveData(compound);
  if (isJohnny_)
    entity_nbt::addTag(compound, "Johnny", entity_nbt::intTag(1, 1));
}

void Vindicator::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractIllager::readAdditionalSaveData(compound);
  isJohnny_ = entity_nbt::integerField(compound, "Johnny").value_or(0) != 0;
}

bool Vindicator::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Johnny" ||
         AbstractIllager::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Evoker
// ===========================================================================

Evoker::Evoker(std::string_view typeId) : SpellcasterIllager(typeId) {
  xpReward_ = 10;
}

void Evoker::registerGoals() {
  SpellcasterIllager::registerGoals();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      1, std::make_unique<SpellcasterCastingSpellGoal>(*this));
  goalSelector().addGoal(
      2, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Player},
             8.0f, 0.6, 1.0));
  goalSelector().addGoal(
      3, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Creaking},
             8.0f, 0.6, 1.0));
  goalSelector().addGoal(4, std::make_unique<EvokerSummonSpellGoal>(*this));
  goalSelector().addGoal(5, std::make_unique<EvokerAttackSpellGoal>(*this));
  goalSelector().addGoal(6, std::make_unique<EvokerWololoSpellGoal>(*this));
  goalSelector().addGoal(8, std::make_unique<RandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(9, std::make_unique<LookAtPlayerGoal>(*this, 3.0f));
  addIllagerStandardTargets(*this);
}

bool Evoker::considersEntityAsAlly(const Entity &other) const {
  if (&other == this || SpellcasterIllager::considersEntityAsAlly(other))
    return true;
  if (const auto *vex = dynamic_cast<const Vex *>(&other)) {
    if (lastWorld_) {
      if (const Mob *owner = vex->getOwner(*lastWorld_))
        return considersEntityAsAlly(*owner);
    }
    return vex->ownerUuid() == uuid;
  }
  return false;
}

// ===========================================================================
// Vex
// ===========================================================================

Vex::Vex(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 3;
  entityData_.define(kDataFlagsId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(0));
}

std::unique_ptr<MoveControl> Vex::createMoveControl() {
  return std::make_unique<VexMoveControl>(*this);
}

void Vex::registerGoals() {
  Monster::registerGoals();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<VexChargeAttackGoal>(*this));
  goalSelector().addGoal(8, std::make_unique<VexRandomMoveGoal>(*this));
  goalSelector().addGoal(9, std::make_unique<LookAtPlayerGoal>(*this, 3.0f));
  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this, true));
  targetSelector().addGoal(2, std::make_unique<VexCopyOwnerTargetGoal>(*this));
  targetSelector().addGoal(
      3, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
}

void Vex::setCharging(bool charging) {
  std::int8_t flags = entityData_.get<std::int8_t>(kDataFlagsId);
  flags = charging ? static_cast<std::int8_t>(flags | kFlagIsCharging)
                   : static_cast<std::int8_t>(flags & ~kFlagIsCharging);
  entityData_.set(kDataFlagsId, flags);
}

void Vex::setOwner(const Mob *owner) {
  if (owner) {
    ownerId_ = owner->id;
    ownerUuid_ = owner->uuid;
  } else {
    ownerId_ = 0;
    ownerUuid_ = {};
  }
}

Mob *Vex::getOwner(World &world) const {
  if (ownerId_ != 0) {
    for (const auto &ent : world.entities) {
      if (ent && ent->id == ownerId_ && !ent->isRemoved())
        return dynamic_cast<Mob *>(ent.get());
    }
  }
  if (ownerUuid_ != std::array<std::int32_t, 4>{}) {
    for (const auto &ent : world.entities) {
      if (ent && ent->uuid == ownerUuid_ && !ent->isRemoved())
        return dynamic_cast<Mob *>(ent.get());
    }
  }
  return nullptr;
}

void Vex::tick(World &world) {
  noPhysics = true;
  Monster::tick(world);
  noPhysics = false;
  setNoGravity(true);
  if (hasLimitedLife_ && --limitedLifeTicks_ <= 0) {
    limitedLifeTicks_ = 20;
    hurtServer(world, DamageSource::fromKind(DamageKind::Starve), 1.0f);
  }
}

SpawnGroupData Vex::finalizeSpawn(World &world, SpawnGroupData groupData,
                                  EntitySpawnReason reason) {
  setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::IRON_SWORD, 1));
  setDropChance(EquipmentSlot::MainHand, 0.0f);
  return Monster::finalizeSpawn(world, groupData, reason);
}

void Vex::syncDataFields() {
  Monster::syncDataFields();
}

void Vex::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  if (boundOrigin_.has_value()) {
    entity_nbt::addTag(compound, "bound_pos",
                       entity_nbt::makeIntArray({boundOrigin_->x,
                                                 boundOrigin_->y,
                                                 boundOrigin_->z}));
  }
  if (hasLimitedLife_) {
    entity_nbt::addTag(compound, "life_ticks",
                       entity_nbt::intTag(3, limitedLifeTicks_));
  }
  if (ownerUuid_ != std::array<std::int32_t, 4>{}) {
    entity_nbt::addTag(compound, "owner",
                       entity_nbt::makeIntArray({ownerUuid_[0], ownerUuid_[1],
                                                 ownerUuid_[2], ownerUuid_[3]}));
  }
}

void Vex::readAdditionalSaveData(const nbt::Tag &compound) {
  Monster::readAdditionalSaveData(compound);
  if (const nbt::Tag *bp = entity_nbt::field(compound, "bound_pos");
      bp && bp->isIntArray() && bp->asInts().size() == 3) {
    const auto &ints = bp->asInts();
    boundOrigin_ = Pos{ints[0], ints[1], ints[2]};
  } else {
    boundOrigin_.reset();
  }
  if (auto lt = entity_nbt::integerField(compound, "life_ticks")) {
    setLimitedLife(static_cast<int>(*lt));
  } else {
    hasLimitedLife_ = false;
  }
  if (const nbt::Tag *ow = entity_nbt::field(compound, "owner");
      ow && ow->isIntArray() && ow->asInts().size() == 4) {
    const auto &ints = ow->asInts();
    ownerUuid_ =
        std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
    ownerId_ = 0;
  }
}

bool Vex::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "bound_pos" || name == "life_ticks" || name == "owner" ||
         Monster::isAllowedAdditionalSaveField(name);
}

// ===========================================================================
// Illusioner
// ===========================================================================

Illusioner::Illusioner(std::string_view typeId) : SpellcasterIllager(typeId) {}

void Illusioner::registerGoals() {
  SpellcasterIllager::registerGoals();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      1, std::make_unique<SpellcasterCastingSpellGoal>(*this));
  goalSelector().addGoal(
      3, std::make_unique<AvoidEntityGoal>(
             *this, std::initializer_list<EntityTypeId>{EntityTypeId::Creaking},
             8.0f, 1.0, 1.2));
  goalSelector().addGoal(4, std::make_unique<IllusionerMirrorSpellGoal>(*this));
  goalSelector().addGoal(
      5, std::make_unique<IllusionerBlindnessSpellGoal>(*this));
  goalSelector().addGoal(
      6, std::make_unique<RangedBowAttackGoal>(*this, *this, 0.5, 20, 15.0f));
  goalSelector().addGoal(8, std::make_unique<RandomStrollGoal>(*this, 0.6));
  goalSelector().addGoal(9, std::make_unique<LookAtPlayerGoal>(*this, 3.0f));
  addIllagerStandardTargets(*this);
}

AbstractIllager::IllagerArmPose Illusioner::armPose() const {
  if (isCastingSpell())
    return IllagerArmPose::Spellcasting;
  return isAggressive() ? IllagerArmPose::BowAndArrow
                        : IllagerArmPose::Crossed;
}

SpawnGroupData Illusioner::finalizeSpawn(World &world, SpawnGroupData groupData,
                                         EntitySpawnReason reason) {
  setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::BOW, 1));
  return SpellcasterIllager::finalizeSpawn(world, groupData, reason);
}

void Illusioner::performRangedAttack(World &world, LivingEntity &target,
                                     float distanceFactor) {
  auto arrow = std::make_shared<Arrow>();
  arrow->setOwner(this);
  arrow->setPos(position.x, eyePosition().y - 0.1, position.z);
  const double diffBonus = static_cast<double>(world.difficulty) * 0.11;
  arrow->setBaseDamage(static_cast<double>(distanceFactor) * 2.0 + diffBonus);
  const double xd = target.position.x - position.x;
  const double yd =
      target.position.y + static_cast<double>(target.dimensions().height) / 3.0 -
      arrow->position.y;
  const double zd = target.position.z - position.z;
  const double horiz = std::sqrt(xd * xd + zd * zd);
  const float inaccuracy =
      static_cast<float>(14 - static_cast<int>(world.difficulty) * 4);
  arrow->shoot(world, xd, yd + horiz * 0.2, zd, 1.6f, inaccuracy);
  world.addEntity(std::move(arrow));
}

// ===========================================================================
// Ravager
// ===========================================================================

Ravager::Ravager(std::string_view typeId) : Raider(typeId) {
  xpReward_ = 20;
  attributes_.ensure(AttributeId::KnockbackResistance);
  attributes_.setBaseValue(AttributeId::KnockbackResistance, 0.75);
  attributes_.ensure(AttributeId::AttackKnockback);
  attributes_.setBaseValue(AttributeId::AttackKnockback, 1.5);
  attributes_.ensure(AttributeId::StepHeight);
  attributes_.setBaseValue(AttributeId::StepHeight, 1.0);
  setPathfindingMalus(PathType::LEAVES, 0.0f);
}

void Ravager::registerGoals() {
  Raider::registerGoals();
  goalSelector().addGoal(0, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(4, std::make_unique<MeleeAttackGoal>(*this, 1.0, true));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 0.4));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 6.0f));
  goalSelector().addGoal(10, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  addIllagerStandardTargets(*this);
}

void Ravager::updateControlFlags() {
  const auto controller = getControllingPassenger();
  const bool noController =
      !dynamic_cast<const Mob *>(controller.get()) ||
      dynamic_cast<const Raider *>(controller.get()) != nullptr;
  goalSelector().setControlFlag(Goal::Flag::Move, noController);
  goalSelector().setControlFlag(Goal::Flag::Jump, noController && !isPassenger());
  goalSelector().setControlFlag(Goal::Flag::Look, noController);
  targetSelector().setControlFlag(Goal::Flag::Target, noController);
}

void Ravager::aiStep(World &world) {
  updateControlFlags();
  Raider::aiStep(world);
  if (!isAlive())
    return;

  if (isImmobile()) {
    attributes_.setBaseValue(AttributeId::MovementSpeed, 0.0);
  } else {
    const double targetSpeed = getTarget() ? 0.35 : 0.3;
    const double cur = attributes_.getBaseValue(AttributeId::MovementSpeed);
    attributes_.setBaseValue(AttributeId::MovementSpeed,
                             cur + 0.1 * (targetSpeed - cur));
  }

  if (horizontalCollision && world.rules.mobGriefing) {
    bool destroyed = false;
    const Aabb bb = boundingBox().inflate(0.2);
    const int minX = static_cast<int>(std::floor(bb.minX));
    const int minY = static_cast<int>(std::floor(bb.minY));
    const int minZ = static_cast<int>(std::floor(bb.minZ));
    const int maxX = static_cast<int>(std::floor(bb.maxX));
    const int maxY = static_cast<int>(std::floor(bb.maxY));
    const int maxZ = static_cast<int>(std::floor(bb.maxZ));
    for (int x = minX; x <= maxX; ++x) {
      for (int y = minY; y <= maxY; ++y) {
        for (int z = minZ; z <= maxZ; ++z) {
          const Pos p{x, y, z};
          const BlockState state = world.getBlock(p);
          if (world.hasBlockTag(state, "minecraft:leaves").value_or(false)) {
            BlockLootOptions opts;
            opts.breaker = this;
            world.dropBlockLoot(p, state, opts);
            if (world.removeBlock(p, false))
              destroyed = true;
          }
        }
      }
    }
    if (!destroyed && onGround)
      jumpFromGround(world);
  }

  if (roarTick_ > 0) {
    --roarTick_;
    if (roarTick_ == 10)
      roar(world);
  }
  if (attackTick_ > 0)
    --attackTick_;
  if (stunnedTick_ > 0) {
    --stunnedTick_;
    if (stunnedTick_ == 0)
      roarTick_ = kRoarDuration;
  }
}

bool Ravager::doHurtTarget(World &world, Entity &target) {
  attackTick_ = kAttackDuration;
  world.broadcastEntityEvent(*this, EntityEvent::StartAttacking);
  return Raider::doHurtTarget(world, target);
}

void Ravager::blockedByItem(World &world, LivingEntity &defender) {
  if (roarTick_ != 0)
    return;
  if (world.random.nextDouble() < 0.5) {
    stunnedTick_ = kStunDuration;
    if (!isSilent()) {
      world.playEntitySound("minecraft:entity.ravager.stunned",
                            SoundSource::Hostile, *this);
    }
    world.broadcastEntityEvent(*this, EntityEvent::RavagerStunned);
    defender.push(*this);
  } else {
    strongKnockback(defender);
  }
  defender.hurtMarked = true;
}

void Ravager::strongKnockback(Entity &entity) {
  const double xd = entity.position.x - position.x;
  const double zd = entity.position.z - position.z;
  const double dd = std::max(xd * xd + zd * zd, 0.001);
  entity.push(xd / dd * 4.0, 0.2, zd / dd * 4.0);
}

void Ravager::roar(World &world) {
  if (!isAlive())
    return;
  const Aabb area = boundingBox().inflate(4.0);
  const bool griefing = world.rules.mobGriefing;
  std::vector<std::shared_ptr<LivingEntity>> nearby;
  for (const auto &ent : world.entities) {
    if (!ent || ent->isRemoved() || !ent->isAlive())
      continue;
    if (dynamic_cast<const Ravager *>(ent.get()) != nullptr)
      continue;
    if (!griefing && ent->typeName() == "minecraft:armor_stand")
      continue;
    if (auto le = std::dynamic_pointer_cast<LivingEntity>(ent);
        le && area.intersects(le->boundingBox())) {
      nearby.push_back(std::move(le));
    }
  }
  for (const auto &le : nearby) {
    if (dynamic_cast<const AbstractIllager *>(le.get()) == nullptr) {
      le->hurtServer(world, DamageSource::fromKind(DamageKind::MobAttack, this, this),
                     6.0f);
    }
    if (!le->isPlayer())
      strongKnockback(*le);
  }
  world.gameEvent(GameEventId::EntityAction, position,
                  GameEventContext::of(this));
  world.broadcastEntityEvent(*this, EntityEvent::RavagerRoared);
}

void Ravager::addAdditionalSaveData(nbt::Tag &compound) const {
  Raider::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "AttackTick",
                     entity_nbt::intTag(3, attackTick_));
  entity_nbt::addTag(compound, "StunTick", entity_nbt::intTag(3, stunnedTick_));
  entity_nbt::addTag(compound, "RoarTick", entity_nbt::intTag(3, roarTick_));
}

void Ravager::readAdditionalSaveData(const nbt::Tag &compound) {
  Raider::readAdditionalSaveData(compound);
  if (auto v = entity_nbt::integerField(compound, "AttackTick"))
    attackTick_ = static_cast<int>(*v);
  if (auto v = entity_nbt::integerField(compound, "StunTick"))
    stunnedTick_ = static_cast<int>(*v);
  if (auto v = entity_nbt::integerField(compound, "RoarTick"))
    roarTick_ = static_cast<int>(*v);
}

bool Ravager::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "AttackTick" || name == "StunTick" || name == "RoarTick" ||
         Raider::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
