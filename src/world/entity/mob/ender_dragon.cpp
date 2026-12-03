#include "tuff/world/entity/mob/ender_dragon.hpp"

#include "tuff/world/block/block.hpp"
#include "tuff/world/block/block_drops.hpp"
#include "tuff/world/entity/ai/control/look_control.hpp"
#include "tuff/world/entity/area_effect_cloud.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/fireballs.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/item/enchantment.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/world.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {
namespace {

constexpr double kPi = std::numbers::pi;
constexpr float kPiF = std::numbers::pi_v<float>;
constexpr double kDegToRad = kPi / 180.0;
constexpr float kDegToRadF = kPiF / 180.0f;
constexpr float kRadToDegF = 180.0f / kPiF;

int floorInt(double v) noexcept { return static_cast<int>(std::floor(v)); }

double vec3DistSqr(const Vec3 &a, const Vec3 &b) noexcept {
  return (a - b).lengthSqr();
}

double vec3Dot(const Vec3 &a, const Vec3 &b) noexcept {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

double distToCenterSqr(Pos p, Vec3 v) noexcept {
  const double dx = static_cast<double>(p.x) + 0.5 - v.x;
  const double dy = static_cast<double>(p.y) + 0.5 - v.y;
  const double dz = static_cast<double>(p.z) + 0.5 - v.z;
  return dx * dx + dy * dy + dz * dz;
}

float rotLerpDegrees(float a, float b, float delta) noexcept {
  return a + delta * ai_control::wrapDegrees(b - a);
}

Pos podiumEggHeightPos(World &world, Pos fightOrigin) {
  const int baseY =
      world.height(HeightmapType::MotionBlockingNoLeaves, fightOrigin.x, fightOrigin.z) +
      1;
  return Pos{fightOrigin.x, std::max(world.minY(), baseY), fightOrigin.z};
}

Pos podiumMotionBlockingPos(World &world, Pos fightOrigin) {
  const int baseY =
      world.height(HeightmapType::MotionBlocking, fightOrigin.x, fightOrigin.z) +
      1;
  return Pos{fightOrigin.x, std::max(world.minY(), baseY), fightOrigin.z};
}

ServerPlayer *findNearestSurvivalPlayer(World &world, Vec3 pos, double maxRange,
                                        bool checkLineOfSight,
                                        const Mob *sightFrom = nullptr,
                                        double maxAbsYDiff = -1.0) {
  ServerPlayer *best = nullptr;
  double bestDistSqr =
      maxRange > 0.0 ? maxRange * maxRange : std::numeric_limits<double>::max();
  for (Entity *ent : world.players()) {
    auto *player = dynamic_cast<ServerPlayer *>(ent);
    if (!player || player->isRemoved() || !player->isAlive() ||
        player->isSpectator() || player->creative) {
      continue;
    }
    if (maxAbsYDiff >= 0.0 &&
        std::abs(player->position.y - pos.y) > maxAbsYDiff) {
      continue;
    }
    const double dSq = player->distanceToSqr(pos);
    if (dSq >= bestDistSqr)
      continue;
    if (checkLineOfSight && sightFrom &&
        !sightFrom->hasLineOfSight(world, *player)) {
      continue;
    }
    best = player;
    bestDistSqr = dSq;
  }
  return best;
}

// ===========================================================================
// Concrete EnderDragon Phases (0..10)
// ===========================================================================

class AbstractDragonSittingPhase : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  bool isSitting() const noexcept override { return true; }

  float onHurt(const DamageSource &source, float damage) override {
    if (source.directEntity &&
        (dynamic_cast<const AbstractArrow *>(source.directEntity) != nullptr ||
         dynamic_cast<const AbstractWindCharge *>(source.directEntity) !=
             nullptr)) {
      source.directEntity->igniteForSeconds(1.0f);
      return 0.0f;
    }
    return EnderDragonPhaseInstance::onHurt(source, damage);
  }
};

class DragonHoldingPatternPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::HoldingPattern;
  }

  void begin() override {
    currentPath_.reset();
    targetLocation_.reset();
  }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &world) override {
    const double distToTarget =
        targetLocation_.has_value()
            ? vec3DistSqr(*targetLocation_, dragon_.position)
            : 0.0;
    if (distToTarget < 100.0 || distToTarget > 22500.0 ||
        dragon_.horizontalCollision || dragon_.verticalCollision) {
      findNewTarget(world);
    }
  }

  void onCrystalDestroyed(World &world, EndCrystal &crystal, Pos pos,
                          const DamageSource &source,
                          ServerPlayer *player) override {
    (void)crystal;
    (void)pos;
    (void)source;
    if (player && dragon_.canAttack(*player))
      strafePlayer(world, player);
  }

private:
  void strafePlayer(World &world, LivingEntity *player) {
    dragon_.phaseManager().setPhase(EnderDragonPhaseId::StrafePlayer);
    dragon_.phaseManager().setStrafeTarget(world, player);
  }

  void navigateToNextPathNode(World &world) {
    if (!currentPath_.has_value() || currentPath_->isDone())
      return;
    const Pos cur = currentPath_->currentPos();
    currentPath_->advance();
    double yTarget = 0.0;
    do {
      yTarget = static_cast<double>(cur.y) + world.random.nextFloat() * 20.0f;
    } while (yTarget < static_cast<double>(cur.y));
    targetLocation_ = Vec3{static_cast<double>(cur.x), yTarget,
                           static_cast<double>(cur.z)};
  }

  void findNewTarget(World &world) {
    if (currentPath_.has_value() && currentPath_->isDone()) {
      const Pos egg = podiumEggHeightPos(world, dragon_.fightOrigin());
      const int crystals = dragon_.dragonFight()
                               ? dragon_.dragonFight()->aliveCrystals()
                               : 0;
      if (world.random.nextInt(crystals + 3) == 0) {
        dragon_.phaseManager().setPhase(EnderDragonPhaseId::LandingApproach);
        return;
      }

      ServerPlayer *nearest = findNearestSurvivalPlayer(
          world, Vec3{egg.x + 0.5, static_cast<double>(egg.y), egg.z + 0.5},
          -1.0, false);
      const double distSqr =
          nearest ? distToCenterSqr(egg, nearest->position) / 512.0 : 64.0;
      if (nearest &&
          (world.random.nextInt(std::max(1, static_cast<int>(distSqr + 2.0))) ==
               0 ||
           world.random.nextInt(crystals + 2) == 0)) {
        strafePlayer(world, nearest);
        return;
      }
    }

    if (!currentPath_.has_value() || currentPath_->isDone()) {
      const int currentNodeIndex = dragon_.findClosestNode(world);
      int targetNodeIndex = currentNodeIndex;
      if (world.random.nextInt(8) == 0) {
        clockwise_ = !clockwise_;
        targetNodeIndex = currentNodeIndex + 6;
      }
      targetNodeIndex += clockwise_ ? 1 : -1;

      if (dragon_.dragonFight() && dragon_.dragonFight()->aliveCrystals() >= 0) {
        targetNodeIndex %= 12;
        if (targetNodeIndex < 0)
          targetNodeIndex += 12;
      } else {
        targetNodeIndex -= 12;
        targetNodeIndex &= 7;
        targetNodeIndex += 12;
      }
      currentPath_ =
          dragon_.findPath(world, currentNodeIndex, targetNodeIndex, std::nullopt);
      if (currentPath_.has_value())
        currentPath_->advance();
    }

    navigateToNextPathNode(world);
  }

  std::optional<EnderDragon::FlightPath> currentPath_;
  std::optional<Vec3> targetLocation_;
  bool clockwise_ = false;
};

class DragonStrafePlayerPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::StrafePlayer;
  }

  void begin() override {
    fireballCharge_ = 0;
    targetLocation_.reset();
    currentPath_.reset();
    attackTarget_.reset();
  }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void setTarget(World &world, LivingEntity *target) {
    if (!target) {
      attackTarget_.reset();
      return;
    }
    attackTarget_ = std::dynamic_pointer_cast<LivingEntity>(
        target->weak_from_this().lock());
    const int currentNodeIndex = dragon_.findClosestNode(world);
    const int targetNodeIndex = dragon_.findClosestNode(
        world, target->position.x, target->position.y, target->position.z);
    const Pos bp = target->blockPosition();
    const double xd = static_cast<double>(bp.x) - dragon_.position.x;
    const double zd = static_cast<double>(bp.z) - dragon_.position.z;
    const double sd = std::sqrt(xd * xd + zd * zd);
    const double ho = std::min(0.4 + sd / 80.0 - 1.0, 10.0);
    const int finalY = floorInt(target->position.y + ho);
    currentPath_ = dragon_.findPath(world, currentNodeIndex, targetNodeIndex,
                                    Pos{bp.x, finalY, bp.z});
    if (currentPath_.has_value()) {
      currentPath_->advance();
      navigateToNextPathNode(world);
    }
  }

  void doServerTick(World &world) override {
    auto target = attackTarget_.lock();
    if (!target || target->isRemoved() || !target->isAlive()) {
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
      return;
    }

    if (currentPath_.has_value() && currentPath_->isDone()) {
      const double xTarget = target->position.x + target->deltaMovement.x * 20.0;
      const double zTarget = target->position.z + target->deltaMovement.z * 20.0;
      const double yDiff = target->position.y - dragon_.position.y;
      const double horizDist =
          std::hypot(xTarget - dragon_.position.x, zTarget - dragon_.position.z);
      const double heightOffset = std::min(0.4 + horizDist / 80.0 - 1.0, 10.0);
      if (std::abs(yDiff) < 3.0 || heightOffset > 0.0) {
        targetLocation_ =
            Vec3{xTarget, target->position.y + heightOffset, zTarget};
      }
    }

    const double distToTarget =
        targetLocation_.has_value()
            ? vec3DistSqr(*targetLocation_, dragon_.position)
            : 0.0;
    if (distToTarget < 100.0 || distToTarget > 22500.0) {
      findNewTarget(world);
    }

    if (target->distanceToSqr(dragon_) < 4096.0) {
      if (dragon_.hasLineOfSight(world, *target)) {
        ++fireballCharge_;
        Vec3 aim{target->position.x - dragon_.position.x, 0.0,
                 target->position.z - dragon_.position.z};
        if (aim.lengthSqr() > 1.0e-12)
          aim = aim.normalize();
        Vec3 dir{std::sin(dragon_.yaw * kDegToRadF), 0.0,
                 -std::cos(dragon_.yaw * kDegToRadF)};
        if (dir.lengthSqr() > 1.0e-12)
          dir = dir.normalize();
        const float dot =
            std::clamp(static_cast<float>(vec3Dot(dir, aim)), -1.0f, 1.0f);
        const float angleDegs = std::acos(dot) * kRadToDegF + 0.5f;
        if (fireballCharge_ >= 5 && angleDegs >= 0.0f && angleDegs < 10.0f) {
          const Vec3 viewVector = dragon_.getHeadLookVector(world);
          const double sx = dragon_.head().position.x - viewVector.x;
          const double sy =
              dragon_.head().position.y +
              static_cast<double>(dragon_.head().dimensions().height) * 0.5 +
              0.5;
          const double sz = dragon_.head().position.z - viewVector.z;
          const Vec3 direction{
              target->position.x - sx,
              (target->position.y +
               static_cast<double>(target->dimensions().height) * 0.5) -
                  sy,
              target->position.z - sz};
          if (!dragon_.isSilent())
            world.levelEvent(1017, dragon_.blockPosition(), 0);
          auto fireball = std::make_shared<DragonFireball>(
              world, dragon_, direction.normalize());
          fireball->setPos(sx, sy, sz);
          fireball->oldPosition = fireball->position;
          world.addEntity(std::move(fireball));
          fireballCharge_ = 0;
          if (currentPath_.has_value()) {
            while (!currentPath_->isDone())
              currentPath_->advance();
          }
          dragon_.phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
        }
      } else if (fireballCharge_ > 0) {
        --fireballCharge_;
      }
    } else if (fireballCharge_ > 0) {
      --fireballCharge_;
    }
  }

private:
  void navigateToNextPathNode(World &world) {
    if (!currentPath_.has_value() || currentPath_->isDone())
      return;
    const Pos cur = currentPath_->currentPos();
    currentPath_->advance();
    double yTarget = 0.0;
    do {
      yTarget = static_cast<double>(cur.y) + world.random.nextFloat() * 20.0f;
    } while (yTarget < static_cast<double>(cur.y));
    targetLocation_ = Vec3{static_cast<double>(cur.x), yTarget,
                           static_cast<double>(cur.z)};
  }

  void findNewTarget(World &world) {
    if (!currentPath_.has_value() || currentPath_->isDone()) {
      const int currentNodeIndex = dragon_.findClosestNode(world);
      int targetNodeIndex = currentNodeIndex;
      if (world.random.nextInt(8) == 0) {
        clockwise_ = !clockwise_;
        targetNodeIndex = currentNodeIndex + 6;
      }
      targetNodeIndex += clockwise_ ? 1 : -1;

      if (dragon_.dragonFight() && dragon_.dragonFight()->aliveCrystals() > 0) {
        targetNodeIndex %= 12;
        if (targetNodeIndex < 0)
          targetNodeIndex += 12;
      } else {
        targetNodeIndex -= 12;
        targetNodeIndex &= 7;
        targetNodeIndex += 12;
      }
      currentPath_ =
          dragon_.findPath(world, currentNodeIndex, targetNodeIndex, std::nullopt);
      if (currentPath_.has_value())
        currentPath_->advance();
    }
    navigateToNextPathNode(world);
  }

  int fireballCharge_ = 0;
  std::optional<EnderDragon::FlightPath> currentPath_;
  std::optional<Vec3> targetLocation_;
  std::weak_ptr<LivingEntity> attackTarget_;
  bool clockwise_ = false;
};

class DragonLandingApproachPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::LandingApproach;
  }

  void begin() override {
    currentPath_.reset();
    targetLocation_.reset();
  }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &world) override {
    const double distToTarget =
        targetLocation_.has_value()
            ? vec3DistSqr(*targetLocation_, dragon_.position)
            : 0.0;
    if (distToTarget < 100.0 || distToTarget > 22500.0 ||
        dragon_.horizontalCollision || dragon_.verticalCollision) {
      findNewTarget(world);
    }
  }

private:
  void navigateToNextPathNode(World &world) {
    if (!currentPath_.has_value() || currentPath_->isDone())
      return;
    const Pos cur = currentPath_->currentPos();
    currentPath_->advance();
    double yTarget = 0.0;
    do {
      yTarget = static_cast<double>(cur.y) + world.random.nextFloat() * 20.0f;
    } while (yTarget < static_cast<double>(cur.y));
    targetLocation_ = Vec3{static_cast<double>(cur.x), yTarget,
                           static_cast<double>(cur.z)};
  }

  void findNewTarget(World &world) {
    if (!currentPath_.has_value() || currentPath_->isDone()) {
      const int currentNodeIndex = dragon_.findClosestNode(world);
      const Pos egg = podiumEggHeightPos(world, dragon_.fightOrigin());
      ServerPlayer *nearest = findNearestSurvivalPlayer(
          world, Vec3{egg.x + 0.5, static_cast<double>(egg.y), egg.z + 0.5},
          128.0, true, &dragon_);
      int targetNodeIndex = 0;
      if (nearest) {
        Vec3 aim{nearest->position.x, 0.0, nearest->position.z};
        if (aim.lengthSqr() > 1.0e-12)
          aim = aim.normalize();
        targetNodeIndex = dragon_.findClosestNode(world, -aim.x * 40.0, 105.0,
                                                  -aim.z * 40.0);
      } else {
        targetNodeIndex = dragon_.findClosestNode(
            world, 40.0, static_cast<double>(egg.y), 0.0);
      }
      currentPath_ =
          dragon_.findPath(world, currentNodeIndex, targetNodeIndex, egg);
      if (currentPath_.has_value())
        currentPath_->advance();
    }
    navigateToNextPathNode(world);
    if (currentPath_.has_value() && currentPath_->isDone()) {
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::Landing);
    }
  }

  std::optional<EnderDragon::FlightPath> currentPath_;
  std::optional<Vec3> targetLocation_;
};

class DragonLandingPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::Landing;
  }

  void begin() override { targetLocation_.reset(); }

  float getFlySpeed() const override { return 1.5f; }

  float getTurnSpeed() const override {
    const float rotSpeed =
        static_cast<float>(dragon_.deltaMovement.horizontalDistance()) + 1.0f;
    const float dist = std::min(rotSpeed, 40.0f);
    return dist / rotSpeed;
  }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &world) override {
    if (!targetLocation_.has_value()) {
      const Pos egg = podiumEggHeightPos(world, dragon_.fightOrigin());
      targetLocation_ =
          Vec3{egg.x + 0.5, static_cast<double>(egg.y), egg.z + 0.5};
    }
    if (vec3DistSqr(*targetLocation_, dragon_.position) < 1.0) {
      dragon_.phaseManager().resetSittingFlameCount();
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::SittingScanning);
    }
  }

private:
  std::optional<Vec3> targetLocation_;
};

class DragonTakeoffPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::Takeoff;
  }

  void begin() override {
    firstTick_ = true;
    currentPath_.reset();
    targetLocation_.reset();
  }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &world) override {
    if (!firstTick_ && currentPath_.has_value()) {
      const Pos egg = podiumEggHeightPos(world, dragon_.fightOrigin());
      if (distToCenterSqr(egg, dragon_.position) >= 100.0) {
        dragon_.phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
      }
    } else {
      firstTick_ = false;
      findNewTarget(world);
    }
  }

private:
  void navigateToNextPathNode(World &world) {
    if (!currentPath_.has_value())
      return;
    currentPath_->advance();
    if (!currentPath_->isDone()) {
      const Pos cur = currentPath_->currentPos();
      currentPath_->advance();
      double yTarget = 0.0;
      do {
        yTarget = static_cast<double>(cur.y) + world.random.nextFloat() * 20.0f;
      } while (yTarget < static_cast<double>(cur.y));
      targetLocation_ = Vec3{static_cast<double>(cur.x), yTarget,
                             static_cast<double>(cur.z)};
    }
  }

  void findNewTarget(World &world) {
    const int currentNodeIndex = dragon_.findClosestNode(world);
    const Vec3 look = dragon_.getHeadLookVector(world);
    int targetNodeIndex = dragon_.findClosestNode(
        world, -look.x * 40.0, 105.0, -look.z * 40.0);
    if (dragon_.dragonFight() && dragon_.dragonFight()->aliveCrystals() > 0) {
      targetNodeIndex %= 12;
      if (targetNodeIndex < 0)
        targetNodeIndex += 12;
    } else {
      targetNodeIndex -= 12;
      targetNodeIndex &= 7;
      targetNodeIndex += 12;
    }
    currentPath_ =
        dragon_.findPath(world, currentNodeIndex, targetNodeIndex, std::nullopt);
    navigateToNextPathNode(world);
  }

  bool firstTick_ = false;
  std::optional<EnderDragon::FlightPath> currentPath_;
  std::optional<Vec3> targetLocation_;
};

class DragonSittingFlamingPhase final : public AbstractDragonSittingPhase {
public:
  static constexpr int kFlameDuration = 200;
  static constexpr int kSittingFlameAttacksCount = 4;
  static constexpr int kWarmupTime = 10;

  using AbstractDragonSittingPhase::AbstractDragonSittingPhase;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::SittingFlaming;
  }

  void resetFlameCount() noexcept { flameCount_ = 0; }
  int flameCount() const noexcept { return flameCount_; }

  void begin() override {
    flameTicks_ = 0;
    ++flameCount_;
  }

  void end() override {
    if (auto f = flame_.lock()) {
      f->discard();
    }
    flame_.reset();
  }

  void doServerTick(World &world) override {
    ++flameTicks_;
    if (flameTicks_ >= kFlameDuration) {
      if (flameCount_ >= kSittingFlameAttacksCount) {
        dragon_.phaseManager().setPhase(EnderDragonPhaseId::Takeoff);
      } else {
        dragon_.phaseManager().setPhase(EnderDragonPhaseId::SittingScanning);
      }
    } else if (flameTicks_ == kWarmupTime) {
      Vec3 look{dragon_.head().position.x - dragon_.position.x, 0.0,
                dragon_.head().position.z - dragon_.position.z};
      if (look.lengthSqr() > 1.0e-12)
        look = look.normalize();
      const double x = dragon_.head().position.x + look.x * 2.5;
      const double z = dragon_.head().position.z + look.z * 2.5;
      const double initialY =
          dragon_.head().position.y +
          static_cast<double>(dragon_.head().dimensions().height) * 0.5;
      double y = initialY;
      while (world.isLoaded(Pos{floorInt(x), floorInt(y), floorInt(z)}) &&
             isAirState(world.getBlock(
                 Pos{floorInt(x), floorInt(y), floorInt(z)}))) {
        if (--y < static_cast<double>(world.minY())) {
          y = initialY;
          break;
        }
      }
      y = static_cast<double>(floorInt(y) + 1);
      auto cloud = std::make_shared<AreaEffectCloud>(Vec3{x, y, z});
      cloud->setOwner(&dragon_);
      cloud->setRadius(5.0f);
      cloud->setDuration(kFlameDuration);
      cloud->setCustomParticle(ParticleOptionValue{8, -1, 1.0f});
      cloud->setPotionDurationScale(0.25f);
      cloud->addEffect(MobEffectInstance{MobEffectId::InstantDamage, 1, 0});
      flame_ = cloud;
      world.addEntity(std::move(cloud));
    }
  }

private:
  int flameTicks_ = 0;
  int flameCount_ = 0;
  std::weak_ptr<AreaEffectCloud> flame_;
};

class DragonSittingScanningPhase final : public AbstractDragonSittingPhase {
public:
  static constexpr int kIdleTicks = 100;

  using AbstractDragonSittingPhase::AbstractDragonSittingPhase;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::SittingScanning;
  }

  void begin() override { scanningTime_ = 0; }

  void doServerTick(World &world) override {
    ++scanningTime_;
    ServerPlayer *attackTarget = findNearestSurvivalPlayer(
        world, dragon_.position, 20.0, true, &dragon_, 10.0);
    if (attackTarget) {
      if (scanningTime_ > 25) {
        dragon_.phaseManager().setPhase(EnderDragonPhaseId::SittingAttacking);
      } else {
        Vec3 aim{attackTarget->position.x - dragon_.position.x, 0.0,
                 attackTarget->position.z - dragon_.position.z};
        if (aim.lengthSqr() > 1.0e-12)
          aim = aim.normalize();
        Vec3 dir{std::sin(dragon_.yaw * kDegToRadF), 0.0,
                 -std::cos(dragon_.yaw * kDegToRadF)};
        if (dir.lengthSqr() > 1.0e-12)
          dir = dir.normalize();
        const float dot =
            std::clamp(static_cast<float>(vec3Dot(dir, aim)), -1.0f, 1.0f);
        const float angle = std::acos(dot) * kRadToDegF + 0.5f;
        if (angle < 0.0f || angle > 10.0f) {
          const double xDist =
              attackTarget->position.x - dragon_.head().position.x;
          const double zDist =
              attackTarget->position.z - dragon_.head().position.z;
          const double yRotDelta = std::clamp(
              static_cast<double>(ai_control::wrapDegrees(
                  180.0f -
                  static_cast<float>(std::atan2(xDist, zDist)) * kRadToDegF -
                  dragon_.yaw)),
              -100.0, 100.0);
          dragon_.yRotA *= 0.8f;
          const float rotSpeed =
              static_cast<float>(std::hypot(xDist, zDist)) + 1.0f;
          const float dist = std::min(rotSpeed, 40.0f);
          dragon_.yRotA += static_cast<float>(yRotDelta) * (0.7f / dist / rotSpeed);
          dragon_.yaw += dragon_.yRotA;
        }
      }
    } else if (scanningTime_ >= kIdleTicks) {
      ServerPlayer *chargeTarget = findNearestSurvivalPlayer(
          world, dragon_.position, 150.0, true, &dragon_);
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::Takeoff);
      if (chargeTarget) {
        dragon_.phaseManager().setPhase(EnderDragonPhaseId::ChargingPlayer);
        dragon_.phaseManager().setChargeTarget(chargeTarget->position);
      }
    }
  }

private:
  int scanningTime_ = 0;
};

class DragonSittingAttackingPhase final : public AbstractDragonSittingPhase {
public:
  static constexpr int kRoarDuration = 40;

  using AbstractDragonSittingPhase::AbstractDragonSittingPhase;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::SittingAttacking;
  }

  void begin() override { attackingTicks_ = 0; }

  void doServerTick(World &) override {
    if (attackingTicks_++ >= kRoarDuration) {
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::SittingFlaming);
    }
  }

private:
  int attackingTicks_ = 0;
};

class DragonChargePlayerPhase final : public EnderDragonPhaseInstance {
public:
  static constexpr int kChargeRecoveryTime = 10;

  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::ChargingPlayer;
  }

  void begin() override {
    targetLocation_.reset();
    timeSinceCharge_ = 0;
  }

  void setTarget(Vec3 target) noexcept { targetLocation_ = target; }
  float getFlySpeed() const override { return 3.0f; }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &) override {
    if (!targetLocation_.has_value()) {
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
      return;
    }
    if (timeSinceCharge_ > 0 && timeSinceCharge_++ >= kChargeRecoveryTime) {
      dragon_.phaseManager().setPhase(EnderDragonPhaseId::HoldingPattern);
      return;
    }
    const double distToTarget = vec3DistSqr(*targetLocation_, dragon_.position);
    if (distToTarget < 100.0 || distToTarget > 22500.0 ||
        dragon_.horizontalCollision || dragon_.verticalCollision) {
      ++timeSinceCharge_;
    }
  }

private:
  std::optional<Vec3> targetLocation_;
  int timeSinceCharge_ = 0;
};

class DragonDeathPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::Dying;
  }

  void begin() override {
    targetLocation_.reset();
    time_ = 0;
  }

  float getFlySpeed() const override { return 3.0f; }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &world) override {
    ++time_;
    if (!targetLocation_.has_value()) {
      const Pos egg = podiumMotionBlockingPos(world, dragon_.fightOrigin());
      targetLocation_ =
          Vec3{egg.x + 0.5, static_cast<double>(egg.y), egg.z + 0.5};
    }
    const double distToTarget = vec3DistSqr(*targetLocation_, dragon_.position);
    if (!(distToTarget < 100.0) && !(distToTarget > 22500.0) &&
        !dragon_.horizontalCollision && !dragon_.verticalCollision) {
      dragon_.setHealth(1.0f);
    } else {
      dragon_.setHealth(0.0f);
    }
  }

private:
  std::optional<Vec3> targetLocation_;
  int time_ = 0;
};

class DragonHoverPhase final : public EnderDragonPhaseInstance {
public:
  using EnderDragonPhaseInstance::EnderDragonPhaseInstance;

  EnderDragonPhaseId phaseId() const noexcept override {
    return EnderDragonPhaseId::Hovering;
  }

  bool isSitting() const noexcept override { return true; }
  void begin() override { targetLocation_.reset(); }
  float getFlySpeed() const override { return 1.0f; }

  std::optional<Vec3> getFlyTargetLocation() const override {
    return targetLocation_;
  }

  void doServerTick(World &) override {
    if (!targetLocation_.has_value())
      targetLocation_ = dragon_.position;
  }

private:
  std::optional<Vec3> targetLocation_;
};

} // namespace

// ===========================================================================
// DragonFlightHistory
// ===========================================================================

void DragonFlightHistory::record(double y, float yRot) noexcept {
  const Sample sample{y, yRot};
  if (head_ < 0)
    samples_.fill(sample);
  if (++head_ == kLength)
    head_ = 0;
  samples_[static_cast<std::size_t>(head_)] = sample;
}

DragonFlightHistory::Sample DragonFlightHistory::get(int delay) const noexcept {
  const int idx = (head_ - delay) & kMask;
  return samples_[static_cast<std::size_t>(idx)];
}

DragonFlightHistory::Sample
DragonFlightHistory::get(int delay, float partialTicks) const noexcept {
  const Sample sample = get(delay);
  const Sample sampleOld = get(delay + 1);
  return Sample{sampleOld.y + static_cast<double>(partialTicks) *
                                  (sample.y - sampleOld.y),
                rotLerpDegrees(sampleOld.yRot, sample.yRot, partialTicks)};
}

// ===========================================================================
// EnderDragonPart
// ===========================================================================

EnderDragonPart::EnderDragonPart(EnderDragon &parent, std::string name,
                                 float width, float height)
    : Entity("minecraft:ender_dragon"), parent_(parent),
      partName_(std::move(name)),
      partDimensions_(EntityDimensions::scalable(width, height)) {
  dimensions_ = partDimensions_;
}

bool EnderDragonPart::is(const Entity &other) const {
  return this == &other || &parent_ == &other;
}

bool EnderDragonPart::hurtServer(World &world, const DamageSource &source,
                                 float damage) {
  if (invulnerable)
    return false;
  return parent_.hurt(world, *this, source, damage);
}

// ===========================================================================
// EnderDragonPhaseInstance & EnderDragonPhaseManager
// ===========================================================================

float EnderDragonPhaseInstance::getTurnSpeed() const {
  const float rotSpeed =
      static_cast<float>(dragon_.deltaMovement.horizontalDistance()) + 1.0f;
  const float dist = std::min(rotSpeed, 40.0f);
  return 0.7f / dist / rotSpeed;
}

EnderDragonPhaseManager::EnderDragonPhaseManager(EnderDragon &dragon)
    : dragon_(dragon) {
  phases_[0] = std::make_unique<DragonHoldingPatternPhase>(dragon);
  phases_[1] = std::make_unique<DragonStrafePlayerPhase>(dragon);
  phases_[2] = std::make_unique<DragonLandingApproachPhase>(dragon);
  phases_[3] = std::make_unique<DragonLandingPhase>(dragon);
  phases_[4] = std::make_unique<DragonTakeoffPhase>(dragon);
  phases_[5] = std::make_unique<DragonSittingFlamingPhase>(dragon);
  phases_[6] = std::make_unique<DragonSittingScanningPhase>(dragon);
  phases_[7] = std::make_unique<DragonSittingAttackingPhase>(dragon);
  phases_[8] = std::make_unique<DragonChargePlayerPhase>(dragon);
  phases_[9] = std::make_unique<DragonDeathPhase>(dragon);
  phases_[10] = std::make_unique<DragonHoverPhase>(dragon);
  currentPhase_ = phases_[10].get();
  currentPhase_->begin();
}

EnderDragonPhaseManager::~EnderDragonPhaseManager() = default;

void EnderDragonPhaseManager::setPhase(EnderDragonPhaseId phaseId) {
  const int idx = std::clamp(static_cast<int>(phaseId), 0, 10);
  EnderDragonPhaseInstance *target = phases_[static_cast<std::size_t>(idx)].get();
  if (currentPhase_ == target)
    return;
  if (currentPhase_ != nullptr)
    currentPhase_->end();
  currentPhase_ = target;
  dragon_.entityData_.set(EnderDragon::kDataPhaseId, idx);
  currentPhase_->begin();
}

EnderDragonPhaseInstance &
EnderDragonPhaseManager::phase(EnderDragonPhaseId id) {
  const int idx = std::clamp(static_cast<int>(id), 0, 10);
  return *phases_[static_cast<std::size_t>(idx)];
}

void EnderDragonPhaseManager::setStrafeTarget(World &world,
                                              LivingEntity *target) {
  static_cast<DragonStrafePlayerPhase &>(
      phase(EnderDragonPhaseId::StrafePlayer))
      .setTarget(world, target);
}

void EnderDragonPhaseManager::setChargeTarget(Vec3 target) {
  static_cast<DragonChargePlayerPhase &>(
      phase(EnderDragonPhaseId::ChargingPlayer))
      .setTarget(target);
}

void EnderDragonPhaseManager::resetSittingFlameCount() {
  static_cast<DragonSittingFlamingPhase &>(
      phase(EnderDragonPhaseId::SittingFlaming))
      .resetFlameCount();
}

// ===========================================================================
// EnderDragon
// ===========================================================================

EnderDragon::EnderDragon(std::string_view typeId)
    : Mob(typeId),
      head_(std::make_unique<EnderDragonPart>(*this, "head", 1.0f, 1.0f)),
      neck_(std::make_unique<EnderDragonPart>(*this, "neck", 3.0f, 3.0f)),
      body_(std::make_unique<EnderDragonPart>(*this, "body", 5.0f, 3.0f)),
      tail1_(std::make_unique<EnderDragonPart>(*this, "tail", 2.0f, 2.0f)),
      tail2_(std::make_unique<EnderDragonPart>(*this, "tail", 2.0f, 2.0f)),
      tail3_(std::make_unique<EnderDragonPart>(*this, "tail", 2.0f, 2.0f)),
      wing1_(std::make_unique<EnderDragonPart>(*this, "wing", 4.0f, 4.0f)),
      wing2_(std::make_unique<EnderDragonPart>(*this, "wing", 4.0f, 4.0f)),
      phaseManager_(*this) {
  subEntities_ = {head_.get(),  neck_.get(),  body_.get(),  tail1_.get(),
                  tail2_.get(), tail3_.get(), wing1_.get(), wing2_.get()};
  noPhysics = true;
  entityData_.define(kDataPhaseId, EntityDataSerializer::Int,
                     static_cast<int>(EnderDragonPhaseId::Hovering));
  attributes_.setBaseValue(AttributeId::MaxHealth, 200.0);
  setHealth(200.0f);
}

EnderDragon::~EnderDragon() = default;

void EnderDragon::onAddedToWorld(World &world) {
  Mob::onAddedToWorld(world);
  for (EnderDragonPart *part : subEntities_) {
    if (part && part->id == 0) {
      part->id = world.allocateEntityId();
      if (part->uuid == std::array<std::int32_t, 4>{}) {
        do {
          part->uuid = generateEntityUuid();
        } while (world.hasEntityUuid(part->uuid));
      }
      world.registerSubEntity(*part);
    }
  }
}

void EnderDragon::onRemovedFromWorld(World &world) {
  for (EnderDragonPart *part : subEntities_) {
    if (part)
      world.unregisterSubEntity(*part);
  }
  Mob::onRemovedFromWorld(world);
}

void EnderDragon::tickPart(EnderDragonPart &part, double dx, double dy,
                           double dz) {
  part.setPos(position.x + dx, position.y + dy, position.z + dz);
}

float EnderDragon::getHeadYOffset() const noexcept {
  if (phaseManager_.currentPhase().isSitting())
    return -1.0f;
  const auto p0 = flightHistory_.get(5);
  const auto p1 = flightHistory_.get(0);
  return static_cast<float>(p0.y - p1.y);
}

void EnderDragon::checkCrystals(World &world) {
  if (auto nc = nearestCrystal_.lock()) {
    if (nc->isRemoved()) {
      nearestCrystal_.reset();
    } else if (tickCount % 10 == 0 && health() < maxHealth()) {
      setHealth(health() + 1.0f);
    }
  }

  if (world.random.nextInt(10) == 0) {
    const Aabb area = boundingBox().inflate(32.0);
    std::shared_ptr<EndCrystal> nearest;
    double bestDist = std::numeric_limits<double>::max();
    for (Entity *ent : world.entitiesIn(area)) {
      auto *raw = dynamic_cast<EndCrystal *>(ent);
      if (!raw || raw->isRemoved())
        continue;
      const double dist = raw->distanceToSqr(*this);
      if (dist < bestDist) {
        bestDist = dist;
        nearest = std::dynamic_pointer_cast<EndCrystal>(
            raw->weak_from_this().lock());
      }
    }
    nearestCrystal_ = nearest;
  }
}

void EnderDragon::knockBack(World &world,
                            const std::vector<Entity *> &entities) {
  const Aabb &bodyBox = body_->boundingBox();
  const double xm = (bodyBox.minX + bodyBox.maxX) * 0.5;
  const double zm = (bodyBox.minZ + bodyBox.maxZ) * 0.5;

  for (Entity *entity : entities) {
    if (!entity || entity == this || entity->is( *this ) || entity->isRemoved())
      continue;
    auto *living = dynamic_cast<LivingEntity *>(entity);
    if (!living || !living->isAlive() || living->isSpectator())
      continue;
    if (auto *sp = dynamic_cast<ServerPlayer *>(living); sp && sp->creative)
      continue;

    const double xd = entity->position.x - xm;
    const double zd = entity->position.z - zm;
    const double dd = std::max(xd * xd + zd * zd, 0.1);
    entity->push(xd / dd * 4.0, 0.2, zd / dd * 4.0);
    if (!phaseManager_.currentPhase().isSitting() &&
        living->lastHurtByMobTimestamp() < entity->tickCount - 2) {
      const DamageSource src =
          DamageSource::fromKind(DamageKind::MobAttack, this, this);
      if (entity->hurtServer(world, src, 5.0f))
        EnchantmentHelper::doPostAttackEffects(world, *living, src);
    }
  }
}

void EnderDragon::hurtEntities(World &world,
                               const std::vector<Entity *> &entities) {
  for (Entity *target : entities) {
    if (!target || target == this || target->is(*this) || target->isRemoved())
      continue;
    auto *living = dynamic_cast<LivingEntity *>(target);
    if (!living || !living->isAlive() || living->isSpectator())
      continue;
    if (auto *sp = dynamic_cast<ServerPlayer *>(living); sp && sp->creative)
      continue;

    const DamageSource src =
        DamageSource::fromKind(DamageKind::MobAttack, this, this);
    if (target->hurtServer(world, src, 10.0f))
      EnchantmentHelper::doPostAttackEffects(world, *living, src);
  }
}

bool EnderDragon::checkWalls(World &world, const Aabb &bb) {
  const int x0 = floorInt(bb.minX);
  const int y0 = floorInt(bb.minY);
  const int z0 = floorInt(bb.minZ);
  const int x1 = floorInt(bb.maxX);
  const int y1 = floorInt(bb.maxY);
  const int z1 = floorInt(bb.maxZ);
  bool hitWall = false;
  bool destroyedBlock = false;

  for (int x = x0; x <= x1; ++x) {
    for (int y = y0; y <= y1; ++y) {
      for (int z = z0; z <= z1; ++z) {
        const Pos pos{x, y, z};
        if (!world.isLoaded(pos))
          continue;
        const BlockState state = world.getBlock(pos);
        if (!isAirState(state) &&
            !world.hasBlockTag(state, "minecraft:dragon_transparent")
                 .value_or(false)) {
          if (world.rules.mobGriefing &&
              !world.hasBlockTag(state, "minecraft:dragon_immune")
                   .value_or(false)) {
            if (world.setBlock(pos, Blocks::AIR.defaultState(), 3))
              destroyedBlock = true;
          } else {
            hitWall = true;
          }
        }
      }
    }
  }

  if (destroyedBlock) {
    const Pos randomPos{x0 + world.random.nextInt(std::max(1, x1 - x0 + 1)),
                        y0 + world.random.nextInt(std::max(1, y1 - y0 + 1)),
                        z0 + world.random.nextInt(std::max(1, z1 - z0 + 1))};
    world.levelEvent(2008, randomPos, 0);
  }
  return hitWall;
}

bool EnderDragon::isFlapping() const {
  constexpr float kTwoPi = static_cast<float>(std::numbers::pi * 2.0);
  const float flap = std::cos(flapTime * kTwoPi);
  const float oldFlap = std::cos(oFlapTime * kTwoPi);
  return oldFlap <= -0.3f && flap >= -0.3f;
}

void EnderDragon::aiStep(World &world) {
  processFlappingMovement(world);
  if (!dragonFight_ && world.dragonFight() &&
      world.dragonFight()->dragonUuid() == uuid) {
    dragonFight_ = world.dragonFight();
  }

  oFlapTime = flapTime;
  if (isDeadOrDying()) {
    return;
  }

  checkCrystals(world);
  const Vec3 movement = deltaMovement;
  float flapSpeed =
      0.2f / (static_cast<float>(movement.horizontalDistance()) * 10.0f + 1.0f);
  flapSpeed *= static_cast<float>(std::pow(2.0, movement.y));
  if (phaseManager_.currentPhase().isSitting()) {
    flapTime += 0.1f;
  } else if (inWall) {
    flapTime += flapSpeed * 0.5f;
  } else {
    flapTime += flapSpeed;
  }

  yaw = ai_control::wrapDegrees(yaw);
  if (isNoAi()) {
    flapTime = 0.5f;
    return;
  }

  flightHistory_.record(position.y, yaw);

  EnderDragonPhaseInstance *phasePtr = &phaseManager_.currentPhase();
  phasePtr->doServerTick(world);
  if (phasePtr != &phaseManager_.currentPhase()) {
    phasePtr = &phaseManager_.currentPhase();
    phasePtr->doServerTick(world);
  }

  const std::optional<Vec3> targetLocation = phasePtr->getFlyTargetLocation();
  if (targetLocation.has_value()) {
    const double xdd = targetLocation->x - position.x;
    double ydd = targetLocation->y - position.y;
    const double zdd = targetLocation->z - position.z;
    const double distToTarget = xdd * xdd + ydd * ydd + zdd * zdd;
    const float maxFly = phasePtr->getFlySpeed();
    const double horizDist = std::hypot(xdd, zdd);
    if (horizDist > 0.0) {
      ydd = std::clamp(ydd / horizDist, static_cast<double>(-maxFly),
                       static_cast<double>(maxFly));
    }

    deltaMovement.y += ydd * 0.01;
    yaw = ai_control::wrapDegrees(yaw);
    Vec3 aim = *targetLocation - position;
    if (aim.lengthSqr() > 1.0e-12)
      aim = aim.normalize();
    Vec3 dir{std::sin(yaw * kDegToRadF), deltaMovement.y,
             -std::cos(yaw * kDegToRadF)};
    if (dir.lengthSqr() > 1.0e-12)
      dir = dir.normalize();
    const float dot =
        std::max((static_cast<float>(vec3Dot(dir, aim)) + 0.5f) / 1.5f, 0.0f);

    if (std::abs(xdd) > 1.0e-5 || std::abs(zdd) > 1.0e-5) {
      const float yRotD = std::clamp(
          ai_control::wrapDegrees(
              180.0f - static_cast<float>(std::atan2(xdd, zdd)) * kRadToDegF -
              yaw),
          -50.0f, 50.0f);
      yRotA *= 0.8f;
      yRotA += yRotD * phasePtr->getTurnSpeed();
      yaw += yRotA * 0.1f;
    }

    const float span = static_cast<float>(2.0 / (distToTarget + 1.0));
    moveRelative(0.06f * (dot * span + (1.0f - span)), Vec3{0.0, 0.0, -1.0});
    if (inWall) {
      move(world, MoverType::Self, deltaMovement * 0.8);
    } else {
      move(world, MoverType::Self, deltaMovement);
    }

    const Vec3 actual =
        deltaMovement.lengthSqr() > 1.0e-12 ? deltaMovement.normalize() : Vec3{};
    const double slide = 0.8 + 0.15 * ((vec3Dot(actual, dir) + 1.0) * 0.5);
    deltaMovement = Vec3{deltaMovement.x * slide, deltaMovement.y * 0.91,
                         deltaMovement.z * slide};
  }

  if (horizontalCollision) {
    deltaMovement = Vec3{deltaMovement.x * 0.5, deltaMovement.y,
                         deltaMovement.z * 0.5};
  }

  yBodyRot = yaw;
  std::array<Vec3, 8> oldPartPos{};
  for (std::size_t i = 0; i < subEntities_.size(); ++i)
    oldPartPos[i] = subEntities_[i]->position;

  const float tilt =
      static_cast<float>(flightHistory_.get(5).y - flightHistory_.get(10).y) *
      10.0f * kDegToRadF;
  const float ccTilt = std::cos(tilt);
  const float ssTilt = std::sin(tilt);
  const float rot1 = yaw * kDegToRadF;
  const float ss1 = std::sin(rot1);
  const float cc1 = std::cos(rot1);

  tickPart(*body_, ss1 * 0.5, 0.0, -cc1 * 0.5);
  tickPart(*wing1_, cc1 * 4.5, 2.0, ss1 * 4.5);
  tickPart(*wing2_, cc1 * -4.5, 2.0, ss1 * -4.5);

  if (hurtTime == 0) {
    knockBack(world,
              world.entitiesIn(wing1_->boundingBox().inflate(4.0, 2.0, 4.0)
                                   .move(0.0, -2.0, 0.0)));
    knockBack(world,
              world.entitiesIn(wing2_->boundingBox().inflate(4.0, 2.0, 4.0)
                                   .move(0.0, -2.0, 0.0)));
    hurtEntities(world, world.entitiesIn(head_->boundingBox().inflate(1.0)));
    hurtEntities(world, world.entitiesIn(neck_->boundingBox().inflate(1.0)));
  }

  const float ss2 = std::sin(yaw * kDegToRadF - yRotA * 0.01f);
  const float cc2 = std::cos(yaw * kDegToRadF - yRotA * 0.01f);
  const float yOffset = getHeadYOffset();
  tickPart(*head_, ss2 * 6.5 * ccTilt, yOffset + ssTilt * 6.5,
           -cc2 * 6.5 * ccTilt);
  tickPart(*neck_, ss2 * 5.5 * ccTilt, yOffset + ssTilt * 5.5,
           -cc2 * 5.5 * ccTilt);

  const auto p1 = flightHistory_.get(5);
  for (int i = 0; i < 3; ++i) {
    EnderDragonPart *part =
        (i == 0) ? tail1_.get() : (i == 1 ? tail2_.get() : tail3_.get());
    const auto p0 = flightHistory_.get(12 + i * 2);
    const float rot = yaw * kDegToRadF +
                      ai_control::wrapDegrees(p0.yRot - p1.yRot) * kDegToRadF;
    const float ss = std::sin(rot);
    const float cc = std::cos(rot);
    const float dd = static_cast<float>(i + 1) * 2.0f;
    tickPart(*part, -(ss1 * 1.5 + ss * dd) * ccTilt,
             p0.y - p1.y - (dd + 1.5) * ssTilt + 1.5,
             (cc1 * 1.5 + cc * dd) * ccTilt);
  }

  inWall = checkWalls(world, head_->boundingBox()) |
           checkWalls(world, neck_->boundingBox()) |
           checkWalls(world, body_->boundingBox());
  if (dragonFight_)
    dragonFight_->updateDragon(world, *this);

  for (std::size_t i = 0; i < subEntities_.size(); ++i)
    subEntities_[i]->oldPosition = oldPartPos[i];
}

bool EnderDragon::hurt(World &world, EnderDragonPart &part,
                       const DamageSource &source, float damage) {
  if (phaseManager_.currentPhase().phaseId() == EnderDragonPhaseId::Dying)
    return false;
  damage = phaseManager_.currentPhase().onHurt(source, damage);
  if (&part != head_.get())
    damage = damage / 4.0f + std::min(damage, 1.0f);
  if (damage < 0.01f)
    return false;

  const bool isPlayerSource =
      source.causingEntity && source.causingEntity->isPlayer();
  if (isPlayerSource || source.isExplosion || source.alwaysHurtsEnderDragons) {
    const float healthBefore = health();
    reallyHurt(world, source, damage);
    if (isDeadOrDying() && !phaseManager_.currentPhase().isSitting()) {
      setHealth(1.0f);
      phaseManager_.setPhase(EnderDragonPhaseId::Dying);
    }
    if (phaseManager_.currentPhase().isSitting()) {
      sittingDamageReceived_ += healthBefore - health();
      if (sittingDamageReceived_ >
          kSittingAllowedDamagePercentage * maxHealth()) {
        sittingDamageReceived_ = 0.0f;
        phaseManager_.setPhase(EnderDragonPhaseId::Takeoff);
      }
    }
  }
  return true;
}

bool EnderDragon::hurtServer(World &world, const DamageSource &source,
                             float damage) {
  return hurt(world, *body_, source, damage);
}

bool EnderDragon::reallyHurt(World &world, const DamageSource &source,
                             float damage) {
  return Mob::hurtServer(world, source, damage);
}

void EnderDragon::knockback(World &world, double power, double xd, double zd) {
  if (!phaseManager_.currentPhase().isSitting())
    Mob::knockback(world, power, xd, zd);
}

void EnderDragon::kill(World &world) {
  discard();
  world.gameEvent(GameEventId::EntityDie, position, GameEventContext::of(this));
  if (dragonFight_) {
    dragonFight_->updateDragon(world, *this);
    dragonFight_->setDragonKilled(world, *this);
  }
}

void EnderDragon::tickDeath(World &world) {
  if (dragonFight_)
    dragonFight_->updateDragon(world, *this);

  ++dragonDeathTime_;
  int xpCount = 500;
  if (dragonFight_ && !dragonFight_->hasPreviouslyKilledDragon())
    xpCount = 12000;

  if (dragonDeathTime_ > 150 && dragonDeathTime_ % 5 == 0 &&
      world.rules.mobDrops) {
    popBlockExperience(
        world, blockPosition(),
        floorInt(static_cast<float>(xpCount) * 0.08f));
  }
  if (dragonDeathTime_ == 1 && !isSilent())
    world.globalLevelEvent(1028, blockPosition(), 0);

  const Vec3 deathMove{0.0, 0.1, 0.0};
  move(world, MoverType::Self, deathMove);
  for (EnderDragonPart *part : subEntities_) {
    if (part) {
      part->setOldPosAndRot();
      part->setPos(part->position + deathMove);
    }
  }

  if (dragonDeathTime_ >= 200) {
    if (world.rules.mobDrops) {
      popBlockExperience(
          world, blockPosition(),
          floorInt(static_cast<float>(xpCount) * 0.2f));
    }
    if (dragonFight_)
      dragonFight_->setDragonKilled(world, *this);
    discard();
    world.gameEvent(GameEventId::EntityDie, position,
                    GameEventContext::of(this));
  }
}

void EnderDragon::onCrystalDestroyed(World &world, EndCrystal &crystal, Pos pos,
                                     const DamageSource &source) {
  ServerPlayer *player = nullptr;
  if (source.causingEntity && source.causingEntity->isPlayer()) {
    player = dynamic_cast<ServerPlayer *>(source.causingEntity);
  } else {
    player = findNearestSurvivalPlayer(
        world, Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5}, 64.0, false);
  }
  if (nearestCrystal_.lock().get() == &crystal) {
    const DamageSource expSrc = DamageSource::fromKind(
        DamageKind::Explosion, player ? static_cast<Entity *>(player) : nullptr,
        &crystal, crystal.position);
    hurt(world, *head_, expSrc, 10.0f);
  }
  phaseManager_.currentPhase().onCrystalDestroyed(world, crystal, pos, source,
                                                  player);
}

void EnderDragon::ensureNodes(World &world) {
  if (nodesInitialized_)
    return;
  nodesInitialized_ = true;
  for (int i = 0; i < 24; ++i) {
    int yAdjustment = 5;
    int nodeX = 0;
    int nodeZ = 0;
    if (i < 12) {
      const float angle = 2.0f * (-kPiF + (kPiF / 12.0f) * static_cast<float>(i));
      nodeX = floorInt(60.0f * std::cos(angle));
      nodeZ = floorInt(60.0f * std::sin(angle));
    } else if (i < 20) {
      const int mult = i - 12;
      const float angle = 2.0f * (-kPiF + (kPiF / 8.0f) * static_cast<float>(mult));
      nodeX = floorInt(40.0f * std::cos(angle));
      nodeZ = floorInt(40.0f * std::sin(angle));
      yAdjustment += 10;
    } else {
      const int mult = i - 20;
      const float angle = 2.0f * (-kPiF + (kPiF / 4.0f) * static_cast<float>(mult));
      nodeX = floorInt(20.0f * std::cos(angle));
      nodeZ = floorInt(20.0f * std::sin(angle));
    }
    const int hmY =
        world.height(HeightmapType::MotionBlockingNoLeaves, nodeX, nodeZ) + 1;
    const int nodeY = std::max(73, hmY + yAdjustment);
    nodes_[static_cast<std::size_t>(i)] = FlightNode{nodeX, nodeY, nodeZ};
  }

  nodeAdjacency_ = {
      6146,     8197,     8202,     16404,    32808,    32848,
      65696,    131392,   131712,   263424,   526848,   525313,
      1581057,  3166214,  2138120,  6373424,  4358208,  12910976,
      9044480,  9706496,  15216640, 13688832, 11763712, 8257536};
}

int EnderDragon::findClosestNode(World &world) {
  return findClosestNode(world, position.x, position.y, position.z);
}

int EnderDragon::findClosestNode(World &world, double x, double y, double z) {
  ensureNodes(world);
  float closestDist = std::numeric_limits<float>::max();
  int closestIndex = 0;
  for (int i = 0; i < 24; ++i) {
    const FlightNode &node = nodes_[static_cast<std::size_t>(i)];
    const float dx = static_cast<float>(node.x) - static_cast<float>(x);
    const float dy = static_cast<float>(node.y) - static_cast<float>(y);
    const float dz = static_cast<float>(node.z) - static_cast<float>(z);
    const float dSq = dx * dx + dy * dy + dz * dz;
    if (dSq < closestDist) {
      closestDist = dSq;
      closestIndex = i;
    }
  }
  return closestIndex;
}

std::optional<EnderDragon::FlightPath>
EnderDragon::findPath(World &world, int startIndex, int endIndex,
                      std::optional<Pos> finalNodePos) {
  ensureNodes(world);
  if (startIndex < 0 || startIndex >= 24 || endIndex < 0 || endIndex >= 24)
    return std::nullopt;

  for (int i = 0; i < 24; ++i) {
    nodes_[static_cast<std::size_t>(i)].heapIdx = -1;
    nodes_[static_cast<std::size_t>(i)].g = 0.0f;
    nodes_[static_cast<std::size_t>(i)].h = 0.0f;
    nodes_[static_cast<std::size_t>(i)].f = 0.0f;
    nodes_[static_cast<std::size_t>(i)].cameFrom = -1;
    nodes_[static_cast<std::size_t>(i)].closed = false;
  }

  auto nodeDist = [](const FlightNode &a, const FlightNode &b) -> float {
    const float dx = static_cast<float>(b.x - a.x);
    const float dy = static_cast<float>(b.y - a.y);
    const float dz = static_cast<float>(b.z - a.z);
    return std::sqrt(dx * dx + dy * dy + dz * dz);
  };

  FlightNode &from = nodes_[static_cast<std::size_t>(startIndex)];
  const FlightNode &to = nodes_[static_cast<std::size_t>(endIndex)];
  from.g = 0.0f;
  from.h = nodeDist(from, to);
  from.f = from.h;

  std::vector<int> openSet{startIndex};
  from.heapIdx = 0;
  int closestIdx = startIndex;

  while (!openSet.empty()) {
    std::size_t bestPos = 0;
    for (std::size_t i = 1; i < openSet.size(); ++i) {
      if (nodes_[static_cast<std::size_t>(openSet[i])].f <
          nodes_[static_cast<std::size_t>(openSet[bestPos])].f) {
        bestPos = i;
      }
    }
    const int openIdx = openSet[bestPos];
    openSet.erase(openSet.begin() + static_cast<std::ptrdiff_t>(bestPos));

    FlightNode &openNode = nodes_[static_cast<std::size_t>(openIdx)];
    openNode.closed = true;
    openNode.heapIdx = -1;
    if (openIdx == endIndex) {
      closestIdx = endIndex;
      break;
    }

    if (nodeDist(openNode, to) < nodeDist(nodes_[static_cast<std::size_t>(closestIdx)], to))
      closestIdx = openIdx;

    const int neighborStart = openIdx < 12 ? 0 : 12;
    for (int i = neighborStart; i < 24; ++i) {
      if ((nodeAdjacency_[static_cast<std::size_t>(openIdx)] & (1 << i)) == 0)
        continue;
      FlightNode &adj = nodes_[static_cast<std::size_t>(i)];
      if (adj.closed)
        continue;
      const float tentativeG = openNode.g + nodeDist(openNode, adj);
      if (adj.heapIdx < 0 || tentativeG < adj.g) {
        adj.cameFrom = openIdx;
        adj.g = tentativeG;
        adj.h = nodeDist(adj, to);
        adj.f = adj.g + adj.h;
        if (adj.heapIdx < 0) {
          adj.heapIdx = 0;
          openSet.push_back(i);
        }
      }
    }
  }

  FlightPath path;
  if (closestIdx == startIndex) {
    if (!finalNodePos.has_value())
      return std::nullopt;
  }

  int cur = closestIdx;
  while (cur >= 0) {
    const FlightNode &n = nodes_[static_cast<std::size_t>(cur)];
    path.nodes.push_back(Pos{n.x, n.y, n.z});
    cur = n.cameFrom;
  }
  std::reverse(path.nodes.begin(), path.nodes.end());
  if (finalNodePos.has_value() && closestIdx != startIndex)
    path.nodes.push_back(*finalNodePos);
  if (closestIdx == startIndex && !finalNodePos.has_value())
    return std::nullopt;
  return path;
}

Vec3 EnderDragon::getHeadLookVector(World &world) const {
  const auto viewVectorFrom = [](float p, float y) -> Vec3 {
    const float rx = p * kDegToRadF;
    const float ry = -y * kDegToRadF;
    const float cosP = std::cos(rx);
    return Vec3{std::sin(ry) * cosP, -std::sin(rx), std::cos(ry) * cosP};
  };

  const EnderDragonPhaseInstance &phase = phaseManager_.currentPhase();
  if (phase.phaseId() == EnderDragonPhaseId::Landing ||
      phase.phaseId() == EnderDragonPhaseId::Takeoff) {
    const Pos egg = podiumEggHeightPos(world, fightOrigin_);
    const float dist = std::max(
        static_cast<float>(std::sqrt(distToCenterSqr(egg, position))) / 4.0f,
        1.0f);
    const float yOffset = 6.0f / dist;
    return viewVectorFrom(-yOffset * 1.5f * 5.0f, yaw);
  }
  if (phase.isSitting()) {
    return viewVectorFrom(-45.0f, yaw);
  }
  return viewVectorFrom(pitch, yaw);
}

void EnderDragon::syncDataFields() {
  Mob::syncDataFields();
  entityData_.set(kDataPhaseId, static_cast<int>(currentPhaseId()));
}

void EnderDragon::onSyncedDataUpdated(std::uint8_t id) {
  if (id == kDataPhaseId) {
    const int phaseInt = entityData_.get<int>(kDataPhaseId);
    if (phaseInt >= 0 && phaseInt <= 10)
      phaseManager_.setPhase(static_cast<EnderDragonPhaseId>(phaseInt));
  }
  Mob::onSyncedDataUpdated(id);
}

void EnderDragon::addAdditionalSaveData(nbt::Tag &compound) const {
  Mob::addAdditionalSaveData(compound);
  entity_nbt::addTag(
      compound, "DragonPhase",
      entity_nbt::intTag(3, static_cast<int>(currentPhaseId())));
  entity_nbt::addTag(compound, "DragonDeathTime",
                     entity_nbt::intTag(3, dragonDeathTime_));
}

void EnderDragon::readAdditionalSaveData(const nbt::Tag &compound) {
  Mob::readAdditionalSaveData(compound);
  if (auto p = entity_nbt::integerField(compound, "DragonPhase")) {
    const int id = (*p >= 0 && *p <= 10)
                       ? static_cast<int>(*p)
                       : static_cast<int>(EnderDragonPhaseId::HoldingPattern);
    phaseManager_.setPhase(static_cast<EnderDragonPhaseId>(id));
  }
  dragonDeathTime_ = static_cast<int>(
      entity_nbt::integerField(compound, "DragonDeathTime").value_or(0));
}

bool EnderDragon::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "DragonPhase" || name == "DragonDeathTime" ||
         Mob::isAllowedAdditionalSaveField(name);
}

} // namespace tuff
