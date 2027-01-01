#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#endif
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/scores/scoreboard.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/entity/mob/end_mobs.hpp"
#include "tuff/core/shapes.hpp"
#include "tuff/world/entity/ai/control/body_rotation_control.hpp"
#include "tuff/world/entity/ai/control/look_control.hpp"
#include "tuff/world/entity/ai/goal/combat_goals.hpp"
#include "tuff/world/entity/ai/goal/common_goals.hpp"
#include "tuff/world/entity/ai/goal/target_goals.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/shulker_bullet.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "world/entity/entity_nbt_helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace tuff {
namespace {

class ClimbOnTopOfPowderSnowGoal final : public Goal {
public:
  explicit ClimbOnTopOfPowderSnowGoal(Mob &mob) : mob_(mob) {
    setFlags(Goal::Flag::Jump);
  }

  bool canUse(World &world) override {
    if (!(mob_.wasInPowderSnow || mob_.isInPowderSnow) ||
        !mob_.tagBundle().hasTag(mob_.typeName(),
                                EntityTypeTag::PowderSnowWalkableMobs))
      return false;
    const Pos above = mob_.blockPosition().relative(Direction::Up);
    const auto state = world.getBlock(above);
    return state.is(Blocks::POWDER_SNOW) ||
           collisionShape(world, above, state).empty();
  }

  bool requiresUpdateEveryTick() const override { return true; }
  void tick(World &) override { mob_.jumpControl().jump(); }

private:
  Mob &mob_;
};

constexpr float kPiF = static_cast<float>(std::numbers::pi);
constexpr double kCoveredArmorBonus = 20.0;

constexpr int stepX(Direction dir) noexcept {
  switch (dir) {
  case Direction::West:
    return -1;
  case Direction::East:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepY(Direction dir) noexcept {
  switch (dir) {
  case Direction::Down:
    return -1;
  case Direction::Up:
    return 1;
  default:
    return 0;
  }
}

constexpr int stepZ(Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
    return -1;
  case Direction::South:
    return 1;
  default:
    return 0;
  }
}

Aabb contractAabb(const Aabb &a, double xa, double ya, double za) noexcept {
  double minX = a.minX;
  double minY = a.minY;
  double minZ = a.minZ;
  double maxX = a.maxX;
  double maxY = a.maxY;
  double maxZ = a.maxZ;
  if (xa < 0.0) {
    minX -= xa;
  } else if (xa > 0.0) {
    maxX -= xa;
  }
  if (ya < 0.0) {
    minY -= ya;
  } else if (ya > 0.0) {
    maxY -= ya;
  }
  if (za < 0.0) {
    minZ -= za;
  } else if (za > 0.0) {
    maxZ -= za;
  }
  return {minX, minY, minZ, maxX, maxY, maxZ};
}

struct Vec3fLocal {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
};

Vec3fLocal crossVec3f(Vec3fLocal a, Vec3fLocal b) noexcept {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
          a.x * b.y - a.y * b.x};
}

float dotVec3f(Vec3fLocal a, Vec3fLocal b) noexcept {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

/// 对应原版 `Direction.getRotation()` 作用在 `SOUTH` `(0, 0, 1)` 上的局部前向向量：
/// `DOWN`->`SOUTH`, `UP`->`NORTH`, `NORTH`->`DOWN`, `SOUTH`->`UP`, `WEST`->`DOWN`, `EAST`->`DOWN`。
Vec3fLocal shulkerForwardVector(Direction attachOpposite) noexcept {
  switch (attachOpposite) {
  case Direction::Down:
    return {0.0f, 0.0f, 1.0f};
  case Direction::Up:
    return {0.0f, 0.0f, -1.0f};
  case Direction::North:
    return {0.0f, -1.0f, 0.0f};
  case Direction::South:
    return {0.0f, 1.0f, 0.0f};
  case Direction::West:
  case Direction::East:
    return {0.0f, -1.0f, 0.0f};
  }
  return {0.0f, 0.0f, 1.0f};
}

class ShulkerBodyRotationControl final : public BodyRotationControl {
public:
  explicit ShulkerBodyRotationControl(Mob &mob) : BodyRotationControl(mob) {}
  void clientTick() override {}
};

class ShulkerLookControl final : public LookControl {
public:
  explicit ShulkerLookControl(Shulker &shulker)
      : LookControl(shulker), shulker_(shulker) {}

protected:
  void clampHeadRotationToBody() override {}

  std::optional<float> getYRotD() const override {
    const Direction attachOpposite = opposite(shulker_.getAttachFace());
    const Vec3fLocal forward = shulkerForwardVector(attachOpposite);
    const Vec3fLocal up{static_cast<float>(stepX(attachOpposite)),
                        static_cast<float>(stepY(attachOpposite)),
                        static_cast<float>(stepZ(attachOpposite))};
    const Vec3fLocal right = crossVec3f(up, forward);
    const Vec3fLocal out{static_cast<float>(wantedX_ - mob_.position.x),
                         static_cast<float>(wantedY_ - mob_.eyePosition().y),
                         static_cast<float>(wantedZ_ - mob_.position.z)};
    const float deltaRight = dotVec3f(right, out);
    const float deltaForward = dotVec3f(forward, out);
    if (std::abs(deltaRight) <= 1.0e-5f && std::abs(deltaForward) <= 1.0e-5f) {
      return std::nullopt;
    }
    return static_cast<float>(std::atan2(-deltaRight, deltaForward) * 180.0 /
                              std::numbers::pi);
  }

  std::optional<float> getXRotD() const override { return 0.0f; }

private:
  Shulker &shulker_;
};

class ShulkerAttackGoal final : public Goal {
public:
  explicit ShulkerAttackGoal(Shulker &shulker) : shulker_(shulker) {
    setFlags(Goal::Flag::Move | Goal::Flag::Look);
  }

  bool canUse(World &world) override {
    const auto target = shulker_.getTarget();
    return target != nullptr && target->isAlive() &&
           world.difficulty != Difficulty::Peaceful;
  }

  void start(World &world) override {
    attackTime_ = 20;
    shulker_.setPeekAmount(world, 100);
  }

  void stop(World &world) override {
    shulker_.setPeekAmount(world, 0);
  }

  bool requiresUpdateEveryTick() const override { return true; }

  void tick(World &world) override {
    if (world.difficulty == Difficulty::Peaceful)
      return;
    --attackTime_;
    const auto target = shulker_.getTarget();
    if (!target)
      return;
    shulker_.lookControl().setLookAt(*target, 180.0f, 180.0f);
    const double distanceSqr = shulker_.distanceToSqr(*target);
    if (distanceSqr < 400.0) {
      if (attackTime_ <= 0) {
        attackTime_ = 20 + world.random.nextInt(10) * 20 / 2;
        auto bullet = std::make_shared<ShulkerBullet>(
            world, shulker_, *target,
            ShulkerBullet::axisOf(shulker_.getAttachFace()));
        world.addEntity(std::move(bullet));
      }
    } else {
      shulker_.setTarget(nullptr);
    }
  }

private:
  Shulker &shulker_;
  int attackTime_ = 0;
};

class ShulkerPeekGoal final : public Goal {
public:
  explicit ShulkerPeekGoal(Shulker &shulker) : shulker_(shulker) {}

  bool canUse(World &world) override {
    return shulker_.getTarget() == nullptr &&
           world.random.nextInt(reducedTickDelay(40)) == 0 &&
           shulker_.canStayAt(world, shulker_.blockPosition(),
                              shulker_.getAttachFace());
  }

  bool canContinueToUse(World &world) override {
    (void)world;
    return shulker_.getTarget() == nullptr && peekTime_ > 0;
  }

  void start(World &world) override {
    peekTime_ = adjustedTickDelay(20 * (1 + world.random.nextInt(3)));
    shulker_.setPeekAmount(world, 30);
  }

  void stop(World &world) override {
    if (shulker_.getTarget() == nullptr) {
      shulker_.setPeekAmount(world, 0);
    }
  }

  void tick(World &world) override {
    (void)world;
    --peekTime_;
  }

private:
  Shulker &shulker_;
  int peekTime_ = 0;
};

class ShulkerNearestAttackGoal final : public NearestAttackableTargetGoal {
public:
  explicit ShulkerNearestAttackGoal(Shulker &shulker)
      : NearestAttackableTargetGoal(shulker, TargetClass::Player, true),
        shulker_(shulker) {}

  bool canUse(World &world) override {
    if (world.difficulty == Difficulty::Peaceful)
      return false;
    return NearestAttackableTargetGoal::canUse(world);
  }

private:
  Shulker &shulker_;
};

class ShulkerDefenseAttackGoal final : public NearestAttackableTargetGoal {
public:
  explicit ShulkerDefenseAttackGoal(Shulker &shulker)
      : NearestAttackableTargetGoal(
            shulker, TargetClass::Living, 10, true, false,
            [](const LivingEntity &target, World &) {
              return target.type().category == MobCategory::Monster;
            }) {}

  bool canUse(World &world) override {
    return world.scoreboard().getPlayersTeam(
               PlayerDataStorage::formatUuid(mob_.uuid)) &&
           NearestAttackableTargetGoal::canUse(world);
  }

protected:
  Aabb getTargetSearchArea(double r) const override {
    const auto face = static_cast<const Shulker &>(mob_).getAttachFace();
    if (face == Direction::East || face == Direction::West)
      return mob_.boundingBox().inflate(4, r, r);
    if (face == Direction::North || face == Direction::South)
      return mob_.boundingBox().inflate(r, r, 4);
    return mob_.boundingBox().inflate(r, 4, r);
  }
};

} // namespace

// ===========================================================================
// Shulker
// ===========================================================================

Shulker::Shulker(std::string_view typeId) : PathfinderMob(typeId) {
  xpReward_ = 5;
  entityData_.define(kDataAttachFaceId, EntityDataSerializer::Direction,
                     Direction::Down);
  entityData_.define(kDataPeekId, EntityDataSerializer::Byte, std::int8_t{0});
  entityData_.define(kDataColorId, EntityDataSerializer::Byte,
                     static_cast<std::int8_t>(kNoColor));
  updateCoveredArmorModifier(0);
}

void Shulker::registerGoals() {
  goalSelector().addGoal(
      1, std::make_unique<LookAtPlayerGoal>(*this, 8.0f, 0.02f, true));
  goalSelector().addGoal(4, std::make_unique<ShulkerAttackGoal>(*this));
  goalSelector().addGoal(7, std::make_unique<ShulkerPeekGoal>(*this));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this, true));
  targetSelector().addGoal(2, std::make_unique<ShulkerNearestAttackGoal>(*this));
  targetSelector().addGoal(3, std::make_unique<ShulkerDefenseAttackGoal>(*this));
}

std::unique_ptr<LookControl> Shulker::createLookControl() {
  return std::make_unique<ShulkerLookControl>(*this);
}

std::unique_ptr<BodyRotationControl> Shulker::createBodyControl() {
  return std::make_unique<ShulkerBodyRotationControl>(*this);
}

Direction Shulker::getAttachFace() const {
  return entityData_.get<Direction>(kDataAttachFaceId);
}

void Shulker::setAttachFace(Direction face) {
  entityData_.set(kDataAttachFaceId, face);
}

void Shulker::onSyncedDataUpdated(std::uint8_t id) {
  PathfinderMob::onSyncedDataUpdated(id);
  if (id == kDataAttachFaceId)
    syncSectionBoundingBox();
}

int Shulker::getRawPeekAmount() const {
  return static_cast<int>(
      static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataPeekId)));
}

void Shulker::updateCoveredArmorModifier(int peekAmount) {
  AttributeInstance &armor = attributes_.ensure(AttributeId::Armor);
  armor.removeModifier(kCoveredArmorModifierId);
  if (peekAmount == 0) {
    armor.addPermanentModifier(
        AttributeModifier{std::string(kCoveredArmorModifierId),
                          kCoveredArmorBonus, AttributeOp::AddValue, true});
  }
  refreshDirtyAttributes();
}

void Shulker::setRawPeekAmount(int amount) {
  const int clamped = std::clamp(amount, 0, 100);
  updateCoveredArmorModifier(clamped);
  entityData_.set(kDataPeekId, static_cast<std::int8_t>(clamped));
}

void Shulker::setPeekAmount(World &world, int amount) {
  const int clamped = std::clamp(amount, 0, 100);
  // A teleport can leave peek at zero without the covered armor modifier.
  setRawPeekAmount(clamped);
  const bool closed = clamped == 0;
  if (!isSilent()) {
    world.playEntitySound(closed ? "minecraft:entity.shulker.close"
                                 : "minecraft:entity.shulker.open",
                          SoundSource::Hostile, *this);
  }
  world.gameEvent(closed ? GameEventId::ContainerClose
                         : GameEventId::ContainerOpen,
                  position, GameEventContext::of(this));
}

float Shulker::getClientPeekAmount(float partialTick) const noexcept {
  return std::lerp(currentPeekAmountO_, currentPeekAmount_, partialTick);
}

std::uint8_t Shulker::getColor() const {
  const auto raw =
      static_cast<std::uint8_t>(entityData_.get<std::int8_t>(kDataColorId));
  return raw <= 15 ? raw : kNoColor;
}

void Shulker::setColor(std::uint8_t color) {
  const std::uint8_t normalized = color <= 15 ? color : kNoColor;
  entityData_.set(kDataColorId, static_cast<std::int8_t>(normalized));
}

float Shulker::getPhysicalPeek(float amount) noexcept {
  return 0.5f - std::sin((0.5f + amount) * kPiF) * 0.5f;
}

Aabb Shulker::getProgressAabb(float size, Direction direction, float progressTo,
                              Vec3 position) {
  return getProgressDeltaAabb(size, direction, -1.0f, progressTo, position);
}

Aabb Shulker::getProgressDeltaAabb(float size, Direction direction,
                                   float progressFrom, float progressTo,
                                   Vec3 position) {
  const double s = static_cast<double>(size);
  const Aabb boundsAtBottomCenter{-s * 0.5, 0.0, -s * 0.5, s * 0.5, s, s * 0.5};
  const double maxMovement = std::max(progressFrom, progressTo);
  const double minMovement = std::min(progressFrom, progressTo);
  const int sx = stepX(direction);
  const int sy = stepY(direction);
  const int sz = stepZ(direction);
  const Aabb expanded = boundsAtBottomCenter.expandTowards(
      Vec3{static_cast<double>(sx) * maxMovement * s,
           static_cast<double>(sy) * maxMovement * s,
           static_cast<double>(sz) * maxMovement * s});
  const Aabb contracted =
      contractAabb(expanded,
                   -static_cast<double>(sx) * (1.0 + minMovement) * s,
                   -static_cast<double>(sy) * (1.0 + minMovement) * s,
                   -static_cast<double>(sz) * (1.0 + minMovement) * s);
  return contracted.move(position.x, position.y, position.z);
}

Aabb Shulker::boundingBox() const { return makeBoundingBox(position); }

Aabb Shulker::makeBoundingBox(Vec3 pos) const {
  const float scale = static_cast<float>(attributeValue(AttributeId::Scale));
  const float physPeek = getPhysicalPeek(currentPeekAmount_);
  return getProgressAabb(scale, opposite(getAttachFace()), physPeek, pos);
}

void Shulker::setPos(double x, double y, double z) {
  const Pos oldPos = blockPosition();
  if (isPassenger()) {
    Entity::setPos(x, y, z);
  } else {
    Entity::setPos(std::floor(x) + 0.5, std::floor(y + 0.5),
                   std::floor(z) + 0.5);
  }
  const Pos newPos = blockPosition();
  if (tickCount != 0 && newPos != oldPos) {
    entityData_.set(kDataPeekId, std::int8_t{0});
  }
  lastAttachBlockPos_ = newPos;
  hasLastAttachBlockPos_ = true;
}

bool Shulker::isPositionBlocked(World &world, Pos target) const {
  const BlockState state = world.getBlock(target);
  if (state.isAir())
    return false;
  const bool movingPistonHere =
      state.is(Blocks::MOVING_PISTON) && target == blockPosition();
  return !movingPistonHere;
}

bool Shulker::canStayAt(World &world, Pos pos, Direction face) const {
  if (isPositionBlocked(world, pos))
    return false;
  const Direction oppositeFace = opposite(face);
  const Pos supportPos = pos.relative(face);
  if (!world.isLoaded(supportPos) ||
      !faceSturdy(world, supportPos, world.getBlock(supportPos), oppositeFace,
                  SupportType::Full)) {
    return false;
  }
  const float scale = static_cast<float>(attributeValue(AttributeId::Scale));
  const Vec3 bottomCenter{static_cast<double>(pos.x) + 0.5,
                          static_cast<double>(pos.y),
                          static_cast<double>(pos.z) + 0.5};
  const Aabb fullyOpened =
      getProgressAabb(scale, oppositeFace, 1.0f, bottomCenter).deflate(1.0e-6);
  return world.noCollision(this, fullyOpened);
}

std::optional<Direction>
Shulker::findAttachableSurface(World &world, Pos target) const {
  static constexpr std::array<Direction, 6> kDirections{
      Direction::Down,  Direction::Up,   Direction::North,
      Direction::South, Direction::West, Direction::East};
  for (Direction dir : kDirections) {
    if (canStayAt(world, target, dir))
      return dir;
  }
  return std::nullopt;
}

void Shulker::findNewAttachment(World &world) {
  if (const auto dir = findAttachableSurface(world, blockPosition())) {
    setAttachFace(*dir);
  } else {
    teleportSomewhere(world);
  }
}

void Shulker::move(World &world, MoverType type, Vec3 movement) {
  if (type == MoverType::ShulkerBox) {
    teleportSomewhere(world);
    return;
  }
  PathfinderMob::move(world, type, movement);
}

bool Shulker::teleportSomewhere(World &world) {
  if (isNoAi() || !isAlive())
    return false;
  const Pos current = blockPosition();
  for (int attempt = 0; attempt < 5; ++attempt) {
    const int dx = world.random.nextInt(kMaxTeleportDistance * 2 + 1) -
                   kMaxTeleportDistance;
    const int dy = world.random.nextInt(kMaxTeleportDistance * 2 + 1) -
                   kMaxTeleportDistance;
    const int dz = world.random.nextInt(kMaxTeleportDistance * 2 + 1) -
                   kMaxTeleportDistance;
    const Pos target{current.x + dx, current.y + dy, current.z + dz};
    if (target.y > world.minY() && world.isLoaded(target) &&
        world.getBlock(target).isAir() &&
        world.worldBorder().isWithinBounds(target)) {
      const Aabb unitBox{static_cast<double>(target.x),
                         static_cast<double>(target.y),
                         static_cast<double>(target.z),
                         static_cast<double>(target.x + 1),
                         static_cast<double>(target.y + 1),
                         static_cast<double>(target.z + 1)};
      if (world.noCollision(this, unitBox.deflate(1.0e-6))) {
        if (const auto attachDir = findAttachableSurface(world, target)) {
#ifdef TUFF_PLUGIN_LOADER
          plugin::Action teleport(world, this, TP_TELEPORT);
          if (teleport) {
            teleport.text = "shulker";
            teleport.pos = target;
            teleport.destination = {target.x + 0.5, static_cast<double>(target.y),
                                    target.z + 0.5};
            if (!teleport.allow())
              return false;
          }
#endif
          unRide();
          setAttachFace(*attachDir);
          const Vec3 prevPos = position;
          if (!isSilent()) {
            world.playSound("minecraft:entity.shulker.teleport",
                            SoundSource::Hostile, prevPos);
          }
          setPos(static_cast<double>(target.x) + 0.5,
                 static_cast<double>(target.y),
                 static_cast<double>(target.z) + 0.5);
          world.synchronizeEntityAfterMove(*this, prevPos);
          world.gameEvent(GameEventId::Teleport, current,
                          GameEventContext::of(this));
          entityData_.set(kDataPeekId, std::int8_t{0});
          setTarget(nullptr);
#ifdef TUFF_PLUGIN_LOADER
          teleport.finish(true);
#endif
          return true;
        }
      }
    }
  }
  return false;
}

bool Shulker::updatePeekAmount() {
  currentPeekAmountO_ = currentPeekAmount_;
  const float targetPeek = static_cast<float>(getRawPeekAmount()) * 0.01f;
  if (currentPeekAmount_ == targetPeek) {
    return false;
  }
  if (currentPeekAmount_ > targetPeek) {
    currentPeekAmount_ =
        std::clamp(currentPeekAmount_ - kPeekPerTick, targetPeek, 1.0f);
  } else {
    currentPeekAmount_ =
        std::clamp(currentPeekAmount_ + kPeekPerTick, 0.0f, targetPeek);
  }
  return true;
}

void Shulker::onPeekAmountChange(World &world) {
  const float scale = static_cast<float>(attributeValue(AttributeId::Scale));
  const float physicalPeek = getPhysicalPeek(currentPeekAmount_);
  const float physicalPeekOld = getPhysicalPeek(currentPeekAmountO_);
  const Direction direction = opposite(getAttachFace());

  syncSectionBoundingBox();

  const float push = (physicalPeek - physicalPeekOld) * scale;
  if (push <= 0.0f)
    return;

  const Aabb deltaBox = getProgressDeltaAabb(scale, direction, physicalPeekOld,
                                             physicalPeek, position);
  const Vec3 deltaVec{static_cast<double>(push) * stepX(direction),
                      static_cast<double>(push) * stepY(direction),
                      static_cast<double>(push) * stepZ(direction)};
  for (Entity *entity : world.entitiesIn(deltaBox)) {
    if (!entity || entity == this || entity->isRemoved() ||
        entity->isSpectator() || entity->isPassengerOfSameVehicle(*this)) {
      continue;
    }
    if (dynamic_cast<const Shulker *>(entity) != nullptr || entity->noPhysics) {
      continue;
    }
    entity->move(world, MoverType::Shulker, deltaVec);
  }
}

void Shulker::tick(World &world) {
  if (!isPassenger()) {
    const Vec3 snapped{std::floor(position.x) + 0.5,
                       std::floor(position.y + 0.5),
                       std::floor(position.z) + 0.5};
    if (snapped.x != position.x || snapped.y != position.y ||
        snapped.z != position.z) {
      Entity::setPos(snapped);
    }
  }
  const Pos currentBlockPos = blockPosition();
  if (hasLastAttachBlockPos_ && tickCount != 0 &&
      currentBlockPos != lastAttachBlockPos_) {
    entityData_.set(kDataPeekId, std::int8_t{0});
  }
  lastAttachBlockPos_ = currentBlockPos;
  hasLastAttachBlockPos_ = true;

  PathfinderMob::tick(world);
  deltaMovement = {};

  if (!isPassenger() && !canStayAt(world, blockPosition(), getAttachFace())) {
    findNewAttachment(world);
  }

  if (updatePeekAmount()) {
    onPeekAmountChange(world);
  }
}

void Shulker::travel(World &world, Vec3 input) {
  (void)world;
  (void)input;
  deltaMovement = {};
}

void Shulker::push(Entity &other) { (void)other; }

bool Shulker::hurtServer(World &world, const DamageSource &source,
                         float damage) {
  if (isClosed() &&
      dynamic_cast<const AbstractArrow *>(source.directEntity) != nullptr) {
    return false;
  }
  if (!PathfinderMob::hurtServer(world, source, damage)) {
    return false;
  }
  if (health() < maxHealth() * 0.5f && world.random.nextInt(4) == 0) {
    teleportSomewhere(world);
  } else if (source.kind == DamageKind::Projectile &&
             source.directEntity != nullptr &&
             source.directEntity->typeName() == "minecraft:shulker_bullet") {
    hitByShulkerBullet(world);
  }
  return true;
}

void Shulker::hitByShulkerBullet(World &world) {
  const Vec3 oldPosition = position;
  const Aabb oldAabb = getPhysicalAabb();
  if (!isClosed() && teleportSomewhere(world)) {
    int shulkerCount = 0;
    for (Entity *entity :
         world.entitiesIn(oldAabb.inflate(kOtherShulkerScanRadius))) {
      if (entity && entity->isAlive() &&
          entity->typeName() == "minecraft:shulker") {
        ++shulkerCount;
      }
    }
    const float failureChance =
        static_cast<float>(shulkerCount - 1) /
        static_cast<float>(kOtherShulkerLimit);
    if (!(world.random.nextFloat() < failureChance)) {
      auto baby = std::make_shared<Shulker>();
      baby->setColor(getColor());
      baby->setPos(oldPosition);
      baby->setOldPosAndRot();
      baby->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Breeding);
      world.addEntity(std::move(baby));
    }
  }
}

SpawnGroupData Shulker::finalizeSpawn(Random &random, float specialMultiplier,
                                      SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  yaw = 0.0f;
  yHeadRot = 0.0f;
  setOldPosAndRot();
  return PathfinderMob::finalizeSpawn(random, specialMultiplier, groupData,
                                      reason);
}

SpawnGroupData Shulker::finalizeSpawn(World &world, SpawnGroupData groupData,
                                      EntitySpawnReason reason) {
  yaw = 0.0f;
  yHeadRot = 0.0f;
  setOldPosAndRot();
  return PathfinderMob::finalizeSpawn(world, groupData, reason);
}

void Shulker::syncDataFields() {
  PathfinderMob::syncDataFields();
  entityData_.set(kDataAttachFaceId, getAttachFace());
  entityData_.set(kDataPeekId, static_cast<std::int8_t>(getRawPeekAmount()));
  entityData_.set(kDataColorId, static_cast<std::int8_t>(getColor()));
}

bool Shulker::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "AttachFace" || name == "Peek" || name == "Color" ||
         PathfinderMob::isAllowedAdditionalSaveField(name);
}

void Shulker::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  PathfinderMob::addAdditionalSaveData(compound);
  addTag(compound, "AttachFace", intTag(1, static_cast<int>(getAttachFace())));
  addTag(compound, "Peek", intTag(1, getRawPeekAmount()));
  addTag(compound, "Color", intTag(1, static_cast<int>(getColor())));
}

void Shulker::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto face = integerField(compound, "AttachFace");
      face.has_value() && *face >= 0 && *face <= 5) {
    setAttachFace(static_cast<Direction>(*face));
  } else {
    setAttachFace(Direction::Down);
  }
  const int peek =
      std::clamp(static_cast<int>(integerField(compound, "Peek").value_or(0)),
                 0, 100);
  setRawPeekAmount(peek);
  if (auto color = integerField(compound, "Color");
      color.has_value() && *color >= 0 && *color <= 16) {
    setColor(static_cast<std::uint8_t>(*color));
  } else {
    setColor(kNoColor);
  }
  PathfinderMob::readAdditionalSaveData(compound);
}

// ===========================================================================
// Endermite
// ===========================================================================

Endermite::Endermite(std::string_view typeId) : Monster(typeId) {
  xpReward_ = 3;
}

void Endermite::registerGoals() {
  goalSelector().addGoal(1, std::make_unique<FloatGoal>(*this));
  goalSelector().addGoal(
      1, std::make_unique<ClimbOnTopOfPowderSnowGoal>(*this));
  goalSelector().addGoal(2, std::make_unique<MeleeAttackGoal>(*this, 1.0, false));
  goalSelector().addGoal(
      3, std::make_unique<WaterAvoidingRandomStrollGoal>(*this, 1.0));
  goalSelector().addGoal(7, std::make_unique<LookAtPlayerGoal>(*this, 8.0f));
  goalSelector().addGoal(8, std::make_unique<RandomLookAroundGoal>(*this));

  targetSelector().addGoal(1, std::make_unique<HurtByTargetGoal>(*this, true));
  targetSelector().addGoal(
      2, std::make_unique<NearestAttackableTargetGoal>(
             *this, NearestAttackableTargetGoal::TargetClass::Player, true));
}

void Endermite::tick(World &world) {
  yBodyRot = yaw;
  Monster::tick(world);
}

void Endermite::aiStep(World &world) {
  Monster::aiStep(world);
  if (!persistenceRequired) {
    ++life_;
  }
  if (life_ >= kMaxLife) {
    discard();
  }
}

bool Endermite::isAllowedAdditionalSaveField(std::string_view name) const {
  return name == "Lifetime" || Monster::isAllowedAdditionalSaveField(name);
}

void Endermite::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Monster::addAdditionalSaveData(compound);
  addTag(compound, "Lifetime", intTag(3, life_));
}

void Endermite::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto lt = integerField(compound, "Lifetime")) {
    life_ = static_cast<int>(*lt);
  }
  Monster::readAdditionalSaveData(compound);
}

} // namespace tuff
