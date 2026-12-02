#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/ai/control/smooth_swimming_move_control.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/ranged_and_special_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/ai/navigation/path_navigation.hpp"
#include "tuff/world/entity/ai/pathfinder/walk_node_evaluator.hpp"
#include "tuff/world/entity/ai/util/random_pos.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/projectile/fireballs.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <vector>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kRadToDegF = 180.0f / std::numbers::pi_v<float>;

Entity *findWorldEntityById(World &world, int entityId) {
  if (entityId <= 0)
    return nullptr;
  for (const auto &e : world.entities) {
    if (e && !e->isRemoved() && e->id == entityId)
      return e.get();
  }
  return nullptr;
}

class WitherFlyNodeEvaluator final : public WalkNodeEvaluator {
public:
  PathType getPathType(PathfindingContext &context, int x, int y,
                       int z) override {
    World &world = context.level();
    const Pos pos{x, y, z};
    if (!world.isLoaded(pos))
      return PathType::BLOCKED;
    const BlockState state = world.getBlock(pos);
    if (state.isAir())
      return PathType::OPEN;
    if (fluidHasTag(fluidStateOf(state).getType(), FluidTag::Water))
      return PathType::WATER;
    if (fluidHasTag(fluidStateOf(state).getType(), FluidTag::Lava))
      return PathType::LAVA;
    return PathType::BLOCKED;
  }
};

class WitherFlyingPathNavigation final : public PathNavigation {
public:
  explicit WitherFlyingPathNavigation(Mob &mob) : PathNavigation(mob) {
    ensurePathFinder();
  }

  bool isStableDestination(World &world, Pos pos) const override {
    return !world.getBlock(pos.relative(Direction::Down)).isAir();
  }

  bool canNavigateGround() const noexcept override { return false; }

protected:
  std::unique_ptr<PathFinder> createPathFinder(int maxVisitedNodes) override {
    auto evaluator = std::make_unique<WitherFlyNodeEvaluator>();
    evaluator->setCanPassDoors(false);
    evaluator->setCanFloat(true);
    nodeEvaluator_ = evaluator.get();
    return std::make_unique<PathFinder>(std::move(evaluator), maxVisitedNodes);
  }

  bool canUpdatePath() const override {
    return (canFloat() && (mob_.isInWater() || mob_.isInLava())) ||
           !mob_.isPassenger();
  }

  Vec3 getTempMobPos(World &world) const override {
    (void)world;
    return mob_.position;
  }

  double getGroundY(World &world, const Vec3 &target) const override {
    (void)world;
    return target.y;
  }
};

class WitherDoNothingGoal final : public Goal {
public:
  explicit WitherDoNothingGoal(WitherBoss &wither) : wither_(wither) {
    setFlags(Goal::Flag::Move | Goal::Flag::Jump | Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    (void)world;
    return wither_.getInvulnerableTicks() > 0;
  }

private:
  WitherBoss &wither_;
};

class WaterAvoidingRandomFlyingGoal final : public WaterAvoidingRandomStrollGoal {
public:
  WaterAvoidingRandomFlyingGoal(PathfinderMob &mob, double speedModifier)
      : WaterAvoidingRandomStrollGoal(mob, speedModifier) {}

protected:
  std::optional<Vec3> getPosition(World &world) override {
    if (const auto pos =
            DefaultRandomPos::getPos(world, mob_, 10, 7)) {
      return pos;
    }
    return WaterAvoidingRandomStrollGoal::getPosition(world);
  }
};

bool canWitherAttackEntity(const LivingEntity &target, World &) {
  return !WitherBoss::isWitherFriend(target.typeName()) &&
         target.canBeSeenAsEnemy();
}

} // namespace

// ===========================================================================
// WitherBoss
// ===========================================================================

WitherBoss::WitherBoss(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 50;
  entityData_.define(kDataTargetAId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataTargetBId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataTargetCId, EntityDataSerializer::Int, 0);
  entityData_.define(kDataIdInv, EntityDataSerializer::Int, 0);
  attributes_.ensure(AttributeId::FlyingSpeed);
  attributes_.setBaseValue(AttributeId::FlyingSpeed, 0.6);
  setHealth(maxHealth());
}

std::unique_ptr<MoveControl> WitherBoss::createMoveControl() {
  return std::make_unique<FlyingMoveControl>(*this, 10, false);
}

std::unique_ptr<PathNavigation> WitherBoss::createNavigation() {
  return std::make_unique<WitherFlyingPathNavigation>(*this);
}

void WitherBoss::registerGoals() {
  goalSelector().addGoal(0, std::make_unique<WitherDoNothingGoal>(*this));
  goalSelector().addGoal(
      2, std::make_unique<RangedAttackGoal>(*this, *this, 1.0, 40, 20.0f));
  goalSelector().addGoal(
      5, std::make_unique<WaterAvoidingRandomFlyingGoal>(*this, 1.0));
  goalSelector().addGoal(6, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(7, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Living, 0, false,
             false, &canWitherAttackEntity));
}

bool WitherBoss::isWitherFriend(std::string_view typeName) noexcept {
  if (typeName.rfind("minecraft:", 0) == 0) {
    typeName.remove_prefix(10);
  }
  return typeName == "skeleton" || typeName == "stray" ||
         typeName == "wither_skeleton" || typeName == "skeleton_horse" ||
         typeName == "bogged" || typeName == "parched" ||
         typeName == "zombie" || typeName == "drowned" ||
         typeName == "husk" || typeName == "zombie_villager" ||
         typeName == "zombified_piglin" || typeName == "zoglin" ||
         typeName == "zombie_horse" || typeName == "zombie_nautilus" ||
         typeName == "wither" || typeName == "phantom";
}

bool WitherBoss::canDestroy(const World &world, const BlockState &state) {
  return !state.isAir() &&
         !world.hasBlockTag(state, "minecraft:wither_immune").value_or(false);
}

bool WitherBoss::shouldBlockExplode(const World &world, Pos pos,
                                      const BlockState &state,
                                      float power) const {
  (void)pos;
  (void)power;
  return world.rules.mobGriefing && canDestroy(world, state);
}

int WitherBoss::getInvulnerableTicks() const {
  return entityData_.get<int>(kDataIdInv);
}

void WitherBoss::setInvulnerableTicks(int ticks) {
  entityData_.set(kDataIdInv, std::max(0, ticks));
}

int WitherBoss::getAlternativeTarget(int headIndex) const {
  switch (headIndex) {
  case 0:
    return entityData_.get<int>(kDataTargetAId);
  case 1:
    return entityData_.get<int>(kDataTargetBId);
  case 2:
    return entityData_.get<int>(kDataTargetCId);
  default:
    return 0;
  }
}

void WitherBoss::setAlternativeTarget(int headIndex, int entityId) {
  switch (headIndex) {
  case 0:
    entityData_.set(kDataTargetAId, entityId);
    break;
  case 1:
    entityData_.set(kDataTargetBId, entityId);
    break;
  case 2:
    entityData_.set(kDataTargetCId, entityId);
    break;
  default:
    break;
  }
}

void WitherBoss::makeInvulnerable() {
  setInvulnerableTicks(kInvulnerableTicks);
  setHealth(maxHealth() / 3.0f);
}

bool WitherBoss::addEffect(MobEffectInstance instance, Entity *source) {
  (void)instance;
  (void)source;
  return false;
}

bool WitherBoss::canBeAffected(MobEffectId id) const {
  if (id == MobEffectId::Wither || id == MobEffectId::Regeneration ||
      id == MobEffectId::Poison) {
    return false;
  }
  return Monster::canBeAffected(id);
}

double WitherBoss::getHeadX(int index) const {
  if (index <= 0) {
    return position.x;
  }
  const float headAngle =
      (yBodyRot + static_cast<float>(180 * (index - 1))) *
      static_cast<float>(kPi / 180.0);
  const float cosVal = std::cos(headAngle);
  return position.x + static_cast<double>(cosVal) * 1.3 *
                          attributeValue(AttributeId::Scale);
}

double WitherBoss::getHeadY(int index) const {
  const double height = index <= 0 ? 3.0 : 2.2;
  return position.y + height * attributeValue(AttributeId::Scale);
}

double WitherBoss::getHeadZ(int index) const {
  if (index <= 0) {
    return position.z;
  }
  const float headAngle =
      (yBodyRot + static_cast<float>(180 * (index - 1))) *
      static_cast<float>(kPi / 180.0);
  const float sinVal = std::sin(headAngle);
  return position.z + static_cast<double>(sinVal) * 1.3 *
                          attributeValue(AttributeId::Scale);
}

float WitherBoss::rotlerp(float a, float b, float max) noexcept {
  float diff = ai_control::wrapDegrees(b - a);
  if (diff > max)
    diff = max;
  if (diff < -max)
    diff = -max;
  return a + diff;
}

void WitherBoss::aiStep(World &world) {
  Vec3 dm = deltaMovement.multiply(1.0, 0.6, 1.0);
  if (getAlternativeTarget(0) > 0) {
    if (Entity *target = findWorldEntityById(world, getAlternativeTarget(0))) {
      double yd = dm.y;
      if (position.y < target->position.y ||
          (!isPowered() && position.y < target->position.y + 5.0)) {
        yd = std::max(0.0, yd);
        yd += 0.3 - yd * 0.6;
      }
      dm = Vec3{dm.x, yd, dm.z};
      const Vec3 delta{target->position.x - position.x, 0.0,
                       target->position.z - position.z};
      if (delta.horizontalDistanceSqr() > 9.0) {
        const Vec3 scale = delta.normalize();
        dm = dm + Vec3{scale.x * 0.3 - dm.x * 0.6, 0.0,
                       scale.z * 0.3 - dm.z * 0.6};
      }
    }
  }

  setDeltaMovement(dm);
  if (dm.horizontalDistanceSqr() > 0.05) {
    yaw = static_cast<float>(std::atan2(dm.z, dm.x)) * kRadToDegF - 90.0f;
  }

  Monster::aiStep(world);

  for (int i = 0; i < 2; ++i) {
    yRotOHeads_[i] = yRotHeads_[i];
    xRotOHeads_[i] = xRotHeads_[i];
  }

  for (int i = 0; i < 2; ++i) {
    const int entityId = getAlternativeTarget(i + 1);
    Entity *entity = findWorldEntityById(world, entityId);
    if (entity != nullptr) {
      const double hx = getHeadX(i + 1);
      const double hy = getHeadY(i + 1);
      const double hz = getHeadZ(i + 1);
      const double xd = entity->position.x - hx;
      const double ydx = entity->eyePosition().y - hy;
      const double zd = entity->position.z - hz;
      const double sd = std::sqrt(xd * xd + zd * zd);
      const float yRotD =
          static_cast<float>(std::atan2(zd, xd)) * kRadToDegF - 90.0f;
      const float xRotD =
          -static_cast<float>(std::atan2(ydx, sd)) * kRadToDegF;
      xRotHeads_[i] = rotlerp(xRotHeads_[i], xRotD, 40.0f);
      yRotHeads_[i] = rotlerp(yRotHeads_[i], yRotD, 10.0f);
    } else {
      yRotHeads_[i] = rotlerp(yRotHeads_[i], yBodyRot, 10.0f);
    }
  }
}

void WitherBoss::customServerAiStep(World &world) {
  if (getInvulnerableTicks() > 0) {
    const int newCount = getInvulnerableTicks() - 1;
    if (newCount <= 0) {
      world.explode(this, {position.x, eyePosition().y, position.z}, 7.0f,
                    false, nullptr, ExplosionInteraction::Mob);
      if (!isSilent()) {
        world.globalLevelEvent(LevelEvents::SOUND_WITHER_BOSS_SPAWN,
                               blockPosition(), 0);
      }
    }
    setInvulnerableTicks(newCount);
    if (tickCount % 10 == 0) {
      heal(10.0f);
    }
    return;
  }

  Monster::customServerAiStep(world);

  const TargetingConditions sideTargeting =
      TargetingConditions::forCombat()
          .setRange(20.0)
          .setSelector(&canWitherAttackEntity);

  for (int i = 1; i < 3; ++i) {
    if (tickCount >= nextHeadUpdate_[i - 1]) {
      nextHeadUpdate_[i - 1] = tickCount + 10 + world.random.nextInt(10);
      if ((world.difficulty == Difficulty::Normal ||
           world.difficulty == Difficulty::Hard) &&
          idleHeadUpdates_[i - 1]++ > 15) {
        const double xt =
            world.random.nextDouble(position.x - 10.0, position.x + 10.0);
        const double yt =
            world.random.nextDouble(position.y - 5.0, position.y + 5.0);
        const double zt =
            world.random.nextDouble(position.z - 10.0, position.z + 10.0);
        performRangedAttack(world, i + 1, xt, yt, zt, true);
        idleHeadUpdates_[i - 1] = 0;
      }

      const int headTarget = getAlternativeTarget(i);
      if (headTarget > 0) {
        auto *current =
            dynamic_cast<LivingEntity *>(findWorldEntityById(world, headTarget));
        if (current != nullptr && canAttack(world, *current) &&
            distanceToSqr(*current) <= 900.0 &&
            sensing().hasLineOfSight(world, *current)) {
          performRangedAttack(world, i + 1, *current);
          nextHeadUpdate_[i - 1] = tickCount + 40 + world.random.nextInt(20);
          idleHeadUpdates_[i - 1] = 0;
        } else {
          setAlternativeTarget(i, 0);
        }
      } else {
        const Aabb searchBox = boundingBox().inflate(20.0, 8.0, 20.0);
        std::vector<LivingEntity *> candidates;
        for (Entity *e : world.entitiesIn(searchBox)) {
          if (!e || e == this || e->isRemoved() || !e->isLiving())
            continue;
          auto *living = static_cast<LivingEntity *>(e);
          if (sideTargeting.test(world, this, *living)) {
            candidates.push_back(living);
          }
        }
        if (!candidates.empty()) {
          LivingEntity *selected = candidates[static_cast<std::size_t>(
              world.random.nextInt(static_cast<int>(candidates.size())))];
          setAlternativeTarget(i, selected->id);
        }
      }
    }
  }

  if (const auto target = getTarget()) {
    setAlternativeTarget(0, target->id);
  } else {
    setAlternativeTarget(0, 0);
  }

  if (destroyBlocksTick_ > 0) {
    --destroyBlocksTick_;
    if (destroyBlocksTick_ == 0 && world.rules.mobGriefing) {
      bool destroyed = false;
      const int width =
          static_cast<int>(std::floor(dimensions().width / 2.0f + 1.0f));
      const int height = static_cast<int>(std::floor(dimensions().height));
      const Pos bp = blockPosition();
      for (int bx = bp.x - width; bx <= bp.x + width; ++bx) {
        for (int by = bp.y; by <= bp.y + height; ++by) {
          for (int bz = bp.z - width; bz <= bp.z + width; ++bz) {
            const Pos blockPos{bx, by, bz};
            if (!world.isLoaded(blockPos))
              continue;
            const BlockState state = world.getBlock(blockPos);
            if (canDestroy(world, state)) {
              BlockLootOptions opts;
              opts.breaker = this;
              world.dropBlockLoot(blockPos, state, opts);
              if (world.removeBlock(blockPos, false)) {
                destroyed = true;
              }
            }
          }
        }
      }
      if (destroyed) {
        world.levelEvent(LevelEvents::SOUND_WITHER_BLOCK_BREAK, blockPosition(),
                         0);
      }
    }
  }

  if (tickCount % 20 == 0) {
    heal(1.0f);
  }
}

void WitherBoss::performRangedAttack(World &world, LivingEntity &target,
                                     float distanceFactor) {
  (void)distanceFactor;
  performRangedAttack(world, 0, target);
}

void WitherBoss::performRangedAttack(World &world, int head,
                                     const LivingEntity &target) {
  const bool dangerous = (head == 0) && (world.random.nextFloat() < 0.001f);
  performRangedAttack(world, head, target.position.x,
                      target.position.y + target.eyeHeight() * 0.5,
                      target.position.z, dangerous);
}

void WitherBoss::performRangedAttack(World &world, int head, double tx,
                                     double ty, double tz, bool dangerous) {
  if (!isSilent()) {
    world.levelEvent(LevelEvents::SOUND_WITHER_BOSS_SHOOT, blockPosition(), 0);
  }
  const double hx = getHeadX(head);
  const double hy = getHeadY(head);
  const double hz = getHeadZ(head);
  const Vec3 dir{tx - hx, ty - hy, tz - hz};
  auto skull = std::make_shared<WitherSkull>();
  skull->setOwner(this);
  if (dangerous) {
    skull->setDangerous(true);
  }
  skull->setPos(hx, hy, hz);
  skull->oldPosition = skull->position;
  skull->assignDirectionalMovement(dir, skull->accelerationPower());
  world.addEntity(std::move(skull));
}

bool WitherBoss::hurtServer(World &world, const DamageSource &source,
                            float damage) {
  if (source.kind == DamageKind::Drown ||
      dynamic_cast<const WitherBoss *>(source.causingEntity) != nullptr) {
    return false;
  }
  if (getInvulnerableTicks() > 0 && !source.bypassesInvulnerability) {
    return false;
  }
  if (isPowered()) {
    if (dynamic_cast<const AbstractArrow *>(source.directEntity) != nullptr ||
        dynamic_cast<const AbstractWindCharge *>(source.directEntity) !=
            nullptr) {
      return false;
    }
  }
  if (source.causingEntity != nullptr &&
      isWitherFriend(source.causingEntity->typeName())) {
    return false;
  }

  if (destroyBlocksTick_ <= 0) {
    destroyBlocksTick_ = 20;
  }
  for (int i = 0; i < 2; ++i) {
    idleHeadUpdates_[i] += 3;
  }

  return Monster::hurtServer(world, source, damage);
}

void WitherBoss::dropCustomDeathLoot(World &world, const DamageSource &source,
                                     bool killedByPlayer) {
  Monster::dropCustomDeathLoot(world, source, killedByPlayer);
  auto star = std::make_shared<ItemEntity>(
      world, Vec3{position.x, position.y + 0.5, position.z},
      itemStack(Items::NETHER_STAR, 1));
  star->pickupDelay = 10;
  star->age = -32768; // ItemEntity.setExtendedLifetime()
  world.addEntity(std::move(star));
}

void WitherBoss::checkDespawn(World &world) {
  if (world.difficulty == Difficulty::Peaceful && !type().allowedInPeaceful) {
    discard();
  } else {
    noActionTime = 0;
  }
}

void WitherBoss::syncDataFields() {
  Monster::syncDataFields();
  entityData_.set(kDataIdInv, getInvulnerableTicks());
}

bool WitherBoss::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Invul" || Monster::isAllowedAdditionalSaveField(name);
}

void WitherBoss::addAdditionalSaveData(nbt::Tag &compound) const {
  Monster::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Invul",
                     entity_nbt::intTag(3, getInvulnerableTicks()));
}

void WitherBoss::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const auto invul = entity_nbt::integerField(compound, "Invul")) {
    setInvulnerableTicks(static_cast<int>(*invul));
  } else {
    setInvulnerableTicks(0);
  }
  Monster::readAdditionalSaveData(compound);
}

} // namespace tuff
