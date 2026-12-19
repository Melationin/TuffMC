#include "tuff/world/entity/item/item_entity.hpp"
#include "world/entity/internal.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/spawning/natural_spawner.hpp"
#include "tuff/world/level/spawning/spawn_placement.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <utility>

namespace tuff {
namespace {

double dotVec(Vec3 a, Vec3 b) noexcept {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 normalizeVanilla(Vec3 v) noexcept {
  const double len = v.length();
  return len < static_cast<double>(1.0e-5f) ? Vec3{} : v * (1.0 / len);
}

Vec3 projectedOn(Vec3 v, Vec3 onto) noexcept {
  const double lenSqr = onto.lengthSqr();
  if (lenSqr == 0.0)
    return onto;
  return onto * (dotVec(v, onto) / lenSqr);
}

bool isDescendingRail(Vec3 movement, RailShape shape) noexcept {
  switch (shape) {
  case RailShape::AscendingEast:
    return movement.x < 0.0;
  case RailShape::AscendingWest:
    return movement.x > 0.0;
  case RailShape::AscendingNorth:
    return movement.z > 0.0;
  case RailShape::AscendingSouth:
    return movement.z < 0.0;
  default:
    return false;
  }
}

bool isEligibleForMinecartPickup(const Entity &entity) noexcept {
  // Matches OldMinecartBehavior.java:372-377 & NewMinecartBehavior.java:515-520:
  // excludes Player, IronGolem, AbstractMinecart, and existing passengers;
  // does NOT exclude pushable water mobs (e.g. cod).
  if (!entity.isAlive() || entity.isSpectator())
    return false;
  if (entity.isPlayer() || entity.isMinecart())
    return false;
  if (entity.typeName() == "minecraft:iron_golem")
    return false;
  if (entity.isPassenger())
    return false;
  return true;
}

bool damageSourceIgnitesTnt(const DamageSource &source) {
  if (source.directEntity != nullptr) {
    if (dynamic_cast<const Projectile *>(source.directEntity) != nullptr)
      return source.directEntity->isOnFire();
  }
  return source.isFire || source.isExplosion ||
         source.kind == DamageKind::Fire ||
         source.kind == DamageKind::Lava ||
         source.kind == DamageKind::HotFloor ||
         source.kind == DamageKind::Explosion;
}

Direction directionFromYRot(float yRot) noexcept {
  // 26.1 Direction.fromYRot: 0=South, 1=West, 2=North, 3=East.
  static constexpr std::array<Direction, 4> kBy2d = {
      Direction::South, Direction::West, Direction::North, Direction::East};
  const int idx =
      static_cast<int>(std::floor(static_cast<double>(yRot) / 90.0 + 0.5)) & 3;
  return kBy2d[static_cast<std::size_t>(idx)];
}

Direction directionClockWise(Direction d) noexcept {
  switch (d) {
  case Direction::North:
    return Direction::East;
  case Direction::East:
    return Direction::South;
  case Direction::South:
    return Direction::West;
  case Direction::West:
    return Direction::North;
  default:
    return d;
  }
}

int directionStepX(Direction d) noexcept {
  return d == Direction::East ? 1 : (d == Direction::West ? -1 : 0);
}

int directionStepZ(Direction d) noexcept {
  return d == Direction::South ? 1 : (d == Direction::North ? -1 : 0);
}

VoxelShape minecartDismountNonClimbableShape(World &world, Pos pos) {
  if (!world.isLoaded(pos))
    return {};
  const BlockState state = world.getBlock(pos);
  if (world.hasBlockTag(state, "minecraft:climbable").value_or(false) ||
      (state.block().isTrapdoor() && openOf(state))) {
    return {};
  }
  return collisionShape(world, pos, state);
}

double minecartVoxelShapeMaxYBlocks(const VoxelShape &shape) noexcept {
  if (shape.empty())
    return -std::numeric_limits<double>::infinity();
  double maxY = -std::numeric_limits<double>::infinity();
  for (const ShapeBox &box : shape)
    maxY = std::max(maxY, box.y1 / 16.0);
  return maxY;
}

double minecartVoxelShapeMinYBlocks(const VoxelShape &shape) noexcept {
  double minY = std::numeric_limits<double>::infinity();
  for (const ShapeBox &box : shape)
    minY = std::min(minY, box.y0 / 16.0);
  return minY;
}

// Matches DismountHelper.findCeilingFrom (DismountHelper.java:63-78).
double minecartFindCeilingFrom(World &world, Pos startPos, int blocks,
                               const LivingEntity &passenger) {
  const auto context = CollisionContext::of(&passenger);
  for (int y = 0; y < blocks; ++y) {
    const Pos cursor{startPos.x, startPos.y + y, startPos.z};
    if (!world.isLoaded(cursor))
      continue;
    const VoxelShape shape =
        collisionShape(world, cursor, world.getBlock(cursor), context);
    if (!shape.empty()) {
      return static_cast<double>(startPos.y + y) +
             minecartVoxelShapeMinYBlocks(shape);
    }
  }
  return std::numeric_limits<double>::infinity();
}

bool canMinecartHopperTakeThroughDown(const ContainerBlockEntity &src,
                                      const ItemStack &stack, int slot) {
  if (AbstractFurnaceBlockEntity::matchesType(src.type)) {
    if (slot == 1)
      return stack.is(Items::WATER_BUCKET) || stack.is(Items::BUCKET);
    return slot == 2;
  }
  if (src.type == BlockEntityType::BrewingStand) {
    if (slot < 0 || slot > 3)
      return false;
    return slot == 3 ? stack.is(Items::GLASS_BOTTLE) : true;
  }
  return true;
}

double minecartDismountBlockFloorHeight(World &world, Pos pos) {
  const VoxelShape blockShape = minecartDismountNonClimbableShape(world, pos);
  if (!blockShape.empty())
    return minecartVoxelShapeMaxYBlocks(blockShape);
  const VoxelShape belowShape =
      minecartDismountNonClimbableShape(world, pos.relative(Direction::Down));
  const double belowFloor = minecartVoxelShapeMaxYBlocks(belowShape);
  return belowFloor >= 1.0 ? belowFloor - 1.0
                           : -std::numeric_limits<double>::infinity();
}

} // namespace
Minecart::Minecart(World &world, Vec3 pos, std::string typeName)
    : VehicleEntity(std::move(typeName)) {
  blocksBuilding = true;
  entityData_.define(kDataCustomDisplayBlockId,
                     EntityDataSerializer::OptionalBlockState,
                     customDisplayBlock);
  entityData_.define(kDataDisplayOffsetId, EntityDataSerializer::Int,
                     displayOffset);
  setPos(pos);
  oldPosition = position;
  (void)world;
}
void Minecart::syncDataFields() {
  VehicleEntity::syncDataFields();
  entityData_.set(kDataCustomDisplayBlockId,
                  customDisplayBlock.has_value()
                      ? customDisplayBlock
                      : std::optional<BlockState>(defaultDisplayBlock()));
  entityData_.set(kDataDisplayOffsetId, displayOffset);
}
float Minecart::getBlockSpeedFactor(World &world) const {
  const Pos feet{static_cast<int>(std::floor(position.x)),
                 static_cast<int>(std::floor(position.y)),
                 static_cast<int>(std::floor(position.z))};
  const BlockState block = world.getBlock(feet);
  if (isRailBlock(block))
    return 1.0f;
  return Entity::getBlockSpeedFactor(world);
}
Vec3 Minecart::getPassengerAttachmentPoint(const Entity &passenger,
                                           EntityDimensions,
                                           float scale) const {
  // Matches EntityType.MINECART (EntityType.java:676-678: passengerAttachments(0.1875F))
  // and AbstractMinecart.getPassengerAttachmentPoint (AbstractMinecart.java:52, 181-184):
  // Villager & WanderingTrader use LOWERED_PASSENGER_ATTACHMENT (0, 0, 0).
  if (passenger.typeName() == "minecraft:villager" ||
      passenger.typeName() == "minecraft:wandering_trader") {
    return {0.0, 0.0, 0.0};
  }
  return {0.0, static_cast<double>(0.1875f) * static_cast<double>(scale), 0.0};
}

Vec3 Minecart::getDismountLocationForPassenger(World &world,
                                               LivingEntity &passenger) const {
  // Matches AbstractMinecart.getDismountLocationForPassenger (AbstractMinecart.java:57-59, 186-237)
  // with OldMinecartBehavior.getMotionDirection (OldMinecartBehavior.java:395-397) and
  // MinecartBehavior.getMotionDirection (MinecartBehavior.java:90-92).
  const Direction dir = directionFromYRot(yaw);
  const Direction forward =
      world.minecartImprovements
          ? dir
          : (flipped ? directionClockWise(opposite(dir))
                     : directionClockWise(dir));
  if (forward == Direction::Up || forward == Direction::Down) {
    return Entity::getDismountLocationForPassenger(world, passenger);
  }
  const Direction right = directionClockWise(forward);
  const Direction left = opposite(right);
  const Direction back = opposite(forward);
  const std::array<std::pair<int, int>, 8> offsets = {{
      {directionStepX(right), directionStepZ(right)},
      {directionStepX(left), directionStepZ(left)},
      {directionStepX(back) + directionStepX(right),
       directionStepZ(back) + directionStepZ(right)},
      {directionStepX(back) + directionStepX(left),
       directionStepZ(back) + directionStepZ(left)},
      {directionStepX(forward) + directionStepX(right),
       directionStepZ(forward) + directionStepZ(right)},
      {directionStepX(forward) + directionStepX(left),
       directionStepZ(forward) + directionStepZ(left)},
      {directionStepX(back), directionStepZ(back)},
      {directionStepX(forward), directionStepZ(forward)},
  }};
  const Pos vehicleBlockPos = blockPosition();
  const std::array<Pose, 3> poses{Pose::Standing, Pose::Crouching,
                                  Pose::Swimming};
  const std::size_t poseCount = passenger.isPlayer() ? 3u : 1u;
  for (std::size_t pi = 0; pi < poseCount; ++pi) {
    const Pose pose = poses[pi];
    const EntityDimensions pDims = passenger.getDimensions(pose);
    const double dismountAreaReach =
        static_cast<double>(std::min(pDims.width, 1.0f)) / 2.0;
    const std::array<int, 3> heights{0, 1, -1};
    const std::size_t heightCount = (pose == Pose::Swimming) ? 2u : 3u;
    for (std::size_t hi = 0; hi < heightCount; ++hi) {
      const int offsetY = heights[hi];
      for (const auto &[ox, oz] : offsets) {
        const Pos targetBlockPos{vehicleBlockPos.x + ox,
                                 vehicleBlockPos.y + offsetY,
                                 vehicleBlockPos.z + oz};
        const double blockFloorHeight =
            minecartDismountBlockFloorHeight(world, targetBlockPos);
        if (!std::isinf(blockFloorHeight) && blockFloorHeight < 1.0) {
          const Vec3 location{
              static_cast<double>(targetBlockPos.x) + 0.5,
              static_cast<double>(targetBlockPos.y) + blockFloorHeight,
              static_cast<double>(targetBlockPos.z) + 0.5};
          const Aabb dismountBox{
              location.x - dismountAreaReach,
              location.y,
              location.z - dismountAreaReach,
              location.x + dismountAreaReach,
              location.y + static_cast<double>(pDims.height),
              location.z + dismountAreaReach};
          if (!world.hasBlockCollision(dismountBox, &passenger) &&
              world.worldBorder().isWithinBounds(dismountBox)) {
            passenger.setPose(pose);
            return location;
          }
        }
      }
    }
  }

  // Matches AbstractMinecart.java:220-235 above-vehicle ceiling fallback.
  const double vehicleTop = boundingBox().maxY;
  const Pos ceilingStart{vehicleBlockPos.x,
                         static_cast<int>(std::floor(vehicleTop)),
                         vehicleBlockPos.z};
  for (std::size_t pi = 0; pi < poseCount; ++pi) {
    const Pose pose = poses[pi];
    const double poseHeight =
        static_cast<double>(passenger.getDimensions(pose).height);
    const int blockCoverageY = static_cast<int>(std::ceil(
        vehicleTop - static_cast<double>(ceilingStart.y) + poseHeight));
    const double ceilingAboveVehicle =
        minecartFindCeilingFrom(world, ceilingStart, blockCoverageY, passenger);
    if (vehicleTop + poseHeight <= ceilingAboveVehicle) {
      passenger.setPose(pose);
      break;
    }
  }
  return Entity::getDismountLocationForPassenger(world, passenger);
}
void Minecart::push(Entity &entity) {
  if (entity.noPhysics || noPhysics || hasPassenger(entity))
    return;
  double xa = entity.position.x - position.x;
  double za = entity.position.z - position.z;
  double dd = xa * xa + za * za;
  if (dd >= static_cast<double>(1.0e-4f)) {
    dd = std::sqrt(dd);
    xa /= dd;
    za /= dd;
    double pow = 1.0 / dd;
    if (pow > 1.0)
      pow = 1.0;
    xa *= pow * static_cast<double>(0.1f) * 0.5;
    za *= pow * static_cast<double>(0.1f) * 0.5;
    if (auto *other = dynamic_cast<Minecart *>(&entity)) {
      const bool experimental =
          lastWorld_ != nullptr && lastWorld_->minecartImprovements;
      const double xo =
          experimental ? deltaMovement.x : (other->position.x - position.x);
      const double zo =
          experimental ? deltaMovement.z : (other->position.z - position.z);
      const Vec3 dir = normalizeVanilla({xo, 0.0, zo});
      const Vec3 facing = normalizeVanilla(
          {std::cos(yaw * std::numbers::pi / 180.0), 0.0,
           std::sin(yaw * std::numbers::pi / 180.0)});
      const double dotValue = std::abs(dotVec(dir, facing));
      if (!(dotValue < static_cast<double>(0.8f)) || experimental) {
        const Vec3 movement = deltaMovement;
        const Vec3 entityMovement = other->deltaMovement;
        if (other->isFurnace() && !isFurnace()) {
          deltaMovement = movement.multiply(0.2, 1.0, 0.2);
          push(entityMovement.x - xa, 0.0, entityMovement.z - za);
          other->deltaMovement = entityMovement.multiply(0.95, 1.0, 0.95);
        } else if (!other->isFurnace() && isFurnace()) {
          other->deltaMovement = entityMovement.multiply(0.2, 1.0, 0.2);
          other->push(movement.x + xa, 0.0, movement.z + za);
          deltaMovement = movement.multiply(0.95, 1.0, 0.95);
        } else {
          const double xdd = (entityMovement.x + movement.x) / 2.0;
          const double zdd = (entityMovement.z + movement.z) / 2.0;
          deltaMovement = movement.multiply(0.2, 1.0, 0.2);
          push(xdd - xa, 0.0, zdd - za);
          other->deltaMovement = entityMovement.multiply(0.2, 1.0, 0.2);
          other->push(xdd + xa, 0.0, zdd + za);
        }
      }
    } else {
      push(-xa, 0.0, -za);
      entity.push(xa / 4.0, 0.0, za / 4.0);
    }
  }
}
Pos Minecart::currentBlockPosOrRailBelow(World &world) const {
  int xt = static_cast<int>(std::floor(position.x));
  int yt = static_cast<int>(std::floor(position.y));
  int zt = static_cast<int>(std::floor(position.z));
  if (world.minecartImprovements) {
    const double y = position.y - 0.1 - static_cast<double>(1.0e-5f);
    const int yCheck = static_cast<int>(std::floor(y));
    if (isRailBlock(world.getBlock({xt, yCheck, zt})))
      yt = yCheck;
  } else if (isRailBlock(world.getBlock({xt, yt - 1, zt}))) {
    --yt;
  }
  return {xt, yt, zt};
}
double Minecart::maxSpeed(World &world) const {
  if (world.minecartImprovements) {
    // Matches NewMinecartBehavior.getMaxSpeed (NewMinecartBehavior.java:480-482)
    // and GameRules.MAX_MINECART_SPEED (default 8, range [1, 1000]).
    const int maxSpeedRule = std::clamp(world.rules.maxMinecartSpeed, 1, 1000);
    return static_cast<double>(maxSpeedRule) * (isInWater(world) ? 0.5 : 1.0) /
           20.0;
  }
  return isInWater(world) ? 0.2 : 0.4;
}
Vec3 Minecart::naturalSlowdown(World &world, Vec3 movement) {
  const double factor =
      isVehicle() ? 0.997 : (world.minecartImprovements ? 0.975 : 0.96);
  Vec3 result = movement.multiply(factor, 0.0, factor);
  if (isInWater(world))
    result = result * static_cast<double>(0.95f);
  return result;
}
void Minecart::applyMinecartGravity(World &world) {
  if (!isNoGravity())
    deltaMovement.y -= isInWater(world) ? 0.005 : 0.04;
}
void Minecart::tick(World &world) {
  tickHurtDecay();
  checkBelowWorld(world);
  handlePortal(world);
  if (world.minecartImprovements)
    tickNewBehavior(world);
  else
    tickOldBehavior(world);
  if (isRemoved())
    return;
  if (isInLava(world)) {
    igniteForSeconds(15.0f);
    lavaHurt(world);
    fallDistance *= 0.5;
  }
  firstTick = false;
}

void Minecart::makeStepAlongTrack(World &world, Pos pos, RailShape shape,
                                  double &left) {
  if (world.minecartImprovements)
    left = stepAlongTrackNew(world, pos, shape, left);
  else
    left = 0.0;
}

void Minecart::setNewBehaviorRotation(float yRot, float xRot) {
  const double yRotDiff = std::abs(static_cast<double>(yRot - yaw));
  if (yRotDiff >= 175.0 && yRotDiff <= 185.0) {
    flipped = !flipped;
    yRot -= 180.0f;
    xRot *= -1.0f;
  }
  xRot = std::clamp(xRot, -45.0f, 45.0f);
  pitch = std::fmod(xRot, 360.0f);
  yaw = std::fmod(yRot, 360.0f);
}

void Minecart::adjustToRails(World &, Pos targetBlockPos,
                             const BlockState &currentState) {
  if (!isRailBlock(currentState))
    return;
  const RailShape shape = railShapeOf(currentState);
  const auto exits = railExits(shape);
  const Vec3 exit0{static_cast<double>(exits.first.x) * 0.5,
                   static_cast<double>(exits.first.y) * 0.5,
                   static_cast<double>(exits.first.z) * 0.5};
  const Vec3 exit1{static_cast<double>(exits.second.x) * 0.5,
                   static_cast<double>(exits.second.y) * 0.5,
                   static_cast<double>(exits.second.z) * 0.5};
  Vec3 horizontalOutDirection{exit0.x, 0.0, exit0.z};
  Vec3 horizontalInDirection{exit1.x, 0.0, exit1.z};
  if ((deltaMovement.length() > static_cast<double>(1.0e-5f) &&
       dotVec(deltaMovement, horizontalOutDirection) <
           dotVec(deltaMovement, horizontalInDirection)) ||
      isDescendingRail(horizontalInDirection, shape)) {
    std::swap(horizontalOutDirection, horizontalInDirection);
  }
  float yRot =
      180.0f -
      static_cast<float>(
          std::atan2(horizontalOutDirection.z, horizontalOutDirection.x) *
          180.0 / std::numbers::pi);
  yRot += flipped ? 180.0f : 0.0f;

  const Vec3 previousPosition = position;
  const Vec3 bottomCenter{static_cast<double>(targetBlockPos.x) + 0.5,
                          static_cast<double>(targetBlockPos.y),
                          static_cast<double>(targetBlockPos.z) + 0.5};
  const bool inCorner = exit0.x != exit1.x && exit0.z != exit1.z;
  Vec3 targetPosition;
  if (inCorner) {
    const Vec3 from0to1 = exit1 - exit0;
    const Vec3 from0toPos = previousPosition - bottomCenter - exit0;
    const double denom = dotVec(from0to1, from0to1);
    const Vec3 travelVectorFrom0 =
        denom > 0.0 ? from0to1 * (dotVec(from0to1, from0toPos) / denom)
                    : Vec3{};
    targetPosition = bottomCenter + exit0 + travelVectorFrom0;
    yRot = 180.0f -
           static_cast<float>(
               std::atan2(travelVectorFrom0.z, travelVectorFrom0.x) * 180.0 /
               std::numbers::pi);
    yRot += flipped ? 180.0f : 0.0f;
  } else {
    const bool zSnap = (exit0.x - exit1.x) != 0.0;
    const bool xSnap = (exit0.z - exit1.z) != 0.0;
    targetPosition = {xSnap ? (static_cast<double>(targetBlockPos.x) + 0.5)
                            : previousPosition.x,
                      static_cast<double>(targetBlockPos.y),
                      zSnap ? (static_cast<double>(targetBlockPos.z) + 0.5)
                            : previousPosition.z};
  }
  setPos(targetPosition);
  float xRot = 0.0f;
  const bool inHill = exit0.y != exit1.y;
  if (inHill) {
    const Vec3 inPosition = bottomCenter + horizontalInDirection;
    const double horizontalDistanceFromIn = (inPosition - position).length();
    setPos(position + Vec3{0.0, horizontalDistanceFromIn + 0.1, 0.0});
    xRot = flipped ? 45.0f : -45.0f;
  } else {
    setPos(position + Vec3{0.0, 0.1, 0.0});
  }
  setNewBehaviorRotation(yRot, xRot);
}

bool Minecart::pickupEntitiesNew(World &world, const Aabb &hitbox) {
  if (!isRideable() || isVehicle())
    return false;
  std::vector<Entity *> candidates;
  const std::uint8_t mask =
      static_cast<std::uint8_t>(EntitySectionFlag::Pushable);
  world.forEachEntityInFlags(hitbox, mask, [&](Entity &entity) {
    if (&entity != this && world.isEntityPushableBy(*this, entity)) {
      candidates.push_back(&entity);
    }
  });
  for (Entity *entity : candidates) {
    if (!entity || entity->isRemoved())
      continue;
    if (!isVehicle() && isEligibleForMinecartPickup(*entity)) {
      if (entity->startRiding(*this))
        return true;
    }
  }
  return false;
}

bool Minecart::pushEntitiesNew(World &world, const Aabb &hitbox) {
  bool pushed = false;
  std::vector<Entity *> candidates;
  if (isRideable()) {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(EntitySectionFlag::Pushable) |
        static_cast<std::uint8_t>(EntitySectionFlag::Minecart);
    world.forEachEntityInFlags(hitbox, mask, [&](Entity &entity) {
      if (&entity != this && world.isEntityPushableBy(*this, entity)) {
        candidates.push_back(&entity);
      }
    });
    for (Entity *entity : candidates) {
      if (!entity || entity->isRemoved())
        continue;
      if (entity->isPlayer() || entity->typeName() == "minecraft:iron_golem" ||
          entity->isMinecart() || isVehicle() || entity->isPassenger()) {
        entity->push(*this);
        pushed = true;
      }
    }
  } else {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(EntitySectionFlag::Minecart);
    world.forEachEntityInFlags(hitbox, mask, [&](Entity &entity) {
      if (&entity != this && !entity.isRemoved() && !hasPassenger(entity) &&
          entity.isPushable() && entity.isMinecart()) {
        candidates.push_back(&entity);
      }
    });
    for (Entity *entity : candidates) {
      if (!entity || entity->isRemoved())
        continue;
      entity->push(*this);
      pushed = true;
    }
  }
  return pushed;
}

bool Minecart::pushAndPickupEntitiesNew(World &world) {
  const bool pickedUp =
      pickupEntitiesNew(world, boundingBox().inflate(0.2, 0.0, 0.2));
  if (!horizontalCollision && !verticalCollision)
    return false;
  const bool pushed =
      pushEntitiesNew(world, boundingBox().inflate(1.0e-7));
  return pickedUp && !pushed;
}

double Minecart::stepAlongTrackNew(World &world, Pos pos, RailShape shape,
                                   double movementLeft) {
  if (movementLeft < static_cast<double>(1.0e-5f))
    return 0.0;
  const Vec3 oldPos = position;
  const auto exits = railExits(shape);
  const Pos exit0 = exits.first;
  const Pos exit1 = exits.second;
  Vec3 movement{deltaMovement.x, 0.0, deltaMovement.z};
  if (movement.length() < static_cast<double>(1.0e-5f)) {
    deltaMovement = {};
    return 0.0;
  }
  const bool inHill = exit0.y != exit1.y;
  const Vec3 horizontalInDirection{static_cast<double>(exit1.x) * 0.5, 0.0,
                                   static_cast<double>(exit1.z) * 0.5};
  Vec3 horizontalOutDirection{static_cast<double>(exit0.x) * 0.5, 0.0,
                              static_cast<double>(exit0.z) * 0.5};
  if (dotVec(movement, horizontalOutDirection) <
      dotVec(movement, horizontalInDirection)) {
    horizontalOutDirection = horizontalInDirection;
  }
  const Vec3 bottomCenter{static_cast<double>(pos.x) + 0.5,
                          static_cast<double>(pos.y),
                          static_cast<double>(pos.z) + 0.5};
  Vec3 outPosition =
      bottomCenter + horizontalOutDirection + Vec3{0.0, 0.1, 0.0} +
      normalizeVanilla(horizontalOutDirection) * static_cast<double>(1.0e-5f);
  if (inHill && !isDescendingRail(movement, shape))
    outPosition.y += 1.0;

  const Vec3 towardsOut = normalizeVanilla(outPosition - position);
  const double towardsOutHoriz = towardsOut.horizontalDistance();
  if (towardsOutHoriz > 1.0e-9)
    movement = towardsOut * (movement.length() / towardsOutHoriz);

  Vec3 newPosition =
      oldPos + normalizeVanilla(movement) *
                   (movementLeft * (inHill ? std::numbers::sqrt2 : 1.0));
  if ((outPosition - oldPos).lengthSqr() <=
      (newPosition - oldPos).lengthSqr()) {
    movementLeft = (outPosition - newPosition).horizontalDistance();
    newPosition = outPosition;
  } else {
    movementLeft = 0.0;
  }

  const Vec3 delta = newPosition - oldPos;
  const Vec3 toPosition = position + delta;
  move(world, MoverType::Self, delta);
  if (pushAndPickupEntitiesNew(world))
    move(world, MoverType::Self, toPosition - position);

  const Pos newBlockPos{static_cast<int>(std::floor(newPosition.x)),
                        static_cast<int>(std::floor(newPosition.y)),
                        static_cast<int>(std::floor(newPosition.z))};
  const BlockState newBlockState = world.getBlock(newBlockPos);
  if (inHill) {
    if (isRailBlock(newBlockState)) {
      const RailShape newRailShape = railShapeOf(newBlockState);
      if (deltaMovement.lengthSqr() < 0.005 &&
          railShapeIsSlope(newRailShape) &&
          isDescendingRail(deltaMovement, shape) &&
          !isDescendingRail(deltaMovement, newRailShape)) {
        deltaMovement = {};
        return 0.0;
      }
    }
    const Vec3 outHoriz{outPosition.x, 0.0, outPosition.z};
    const Vec3 posHoriz{position.x, 0.0, position.z};
    const double horizontalDistanceFromOut = (outHoriz - posHoriz).length();
    const double projectYPos =
        outPosition.y + (isDescendingRail(movement, shape)
                             ? horizontalDistanceFromOut
                             : -horizontalDistanceFromOut);
    if (position.y < projectYPos)
      setPos(position.x, projectYPos, position.z);
  }

  if ((position - oldPos).length() < static_cast<double>(1.0e-5f) &&
      (newPosition - oldPos).length() > static_cast<double>(1.0e-5f)) {
    deltaMovement = {};
    return 0.0;
  }
  deltaMovement = movement;
  return movementLeft;
}

void Minecart::tickNewBehavior(World &world) {
  const Pos initPos = currentBlockPosOrRailBelow(world);
  const BlockState initState = world.getBlock(initPos);
  if (firstTick) {
    onRails = isRailBlock(initState);
    adjustToRails(world, initPos, initState);
  }
  applyMinecartGravity(world);

  struct TrackIteration {
    double movementLeft = 0.0;
    bool firstIteration = true;
    bool hasGainedSlopeSpeed = false;
    bool hasHalted = false;
    bool hasBoosted = false;
    bool shouldIterate() const {
      return firstIteration || movementLeft > static_cast<double>(1.0e-5f);
    }
  };

  int guard = 0;
  for (TrackIteration iter; iter.shouldIterate() && isAlive() && guard < 256;
       iter.firstIteration = false, ++guard) {
    const Vec3 initialStepDeltaMovement = deltaMovement;
    const Pos currentPos = currentBlockPosOrRailBelow(world);
    const BlockState currentState = world.getBlock(currentPos);
    const bool nowOnRails = isRailBlock(currentState);
    if (onRails != nowOnRails) {
      onRails = nowOnRails;
      adjustToRails(world, currentPos, currentState);
    }
    if (nowOnRails) {
      resetFallDistance();
      setOldPosAndRot();
      if (currentState.is(Blocks::ACTIVATOR_RAIL))
        activateMinecart(world, currentPos, poweredOf(currentState));
      const RailShape shape = railShapeOf(currentState);
      Vec3 newDelta{initialStepDeltaMovement.x, 0.0,
                    initialStepDeltaMovement.z};
      // 1. Slope speed
      if (!iter.hasGainedSlopeSpeed) {
        double slideSpeed =
            std::max(0.0078125, newDelta.horizontalDistance() * 0.02);
        if (isInWater(world))
          slideSpeed *= 0.2;
        Vec3 sloped = newDelta;
        switch (shape) {
        case RailShape::AscendingEast:
          sloped.x -= slideSpeed;
          break;
        case RailShape::AscendingWest:
          sloped.x += slideSpeed;
          break;
        case RailShape::AscendingNorth:
          sloped.z += slideSpeed;
          break;
        case RailShape::AscendingSouth:
          sloped.z -= slideSpeed;
          break;
        default:
          break;
        }
        if (sloped.horizontalDistanceSqr() != newDelta.horizontalDistanceSqr()) {
          iter.hasGainedSlopeSpeed = true;
          newDelta = sloped;
        }
      }
      // 2. Player rider input (first iteration only, before halt track;
      //    matches NewMinecartBehavior.java:316-322, 365-380).
      if (iter.firstIteration) {
        Vec3 playerInputMovement = newDelta;
        if (auto firstPass = getFirstPassenger();
            firstPass && firstPass->isPlayer()) {
          if (const auto *player =
                  dynamic_cast<const ServerPlayer *>(firstPass.get())) {
            Vec3 moveIntent = pendingRiderInput;
            if (moveIntent.lengthSqr() <= 0.0) {
              moveIntent = player->knownSpeed();
            }
            if (moveIntent.lengthSqr() > 0.0) {
              const Vec3 riderMovement = normalizeVanilla(moveIntent);
              const double ownDist = newDelta.horizontalDistanceSqr();
              if (riderMovement.lengthSqr() > 0.0 && ownDist < 0.01) {
                const Vec3 horizDir =
                    normalizeVanilla({riderMovement.x, 0.0, riderMovement.z});
                playerInputMovement = newDelta + horizDir * 0.001;
              }
            }
          }
        }
        if (playerInputMovement.horizontalDistanceSqr() !=
            newDelta.horizontalDistanceSqr()) {
          iter.hasHalted = true;
          newDelta = playerInputMovement;
        }
      }
      // 3. Halt track
      if (!iter.hasHalted && currentState.is(Blocks::POWERED_RAIL) &&
          !poweredOf(currentState)) {
        const Vec3 halted =
            newDelta.length() < 0.03 ? Vec3{} : newDelta * 0.5;
        if (halted.horizontalDistanceSqr() != newDelta.horizontalDistanceSqr()) {
          iter.hasHalted = true;
          newDelta = halted;
        }
      }
      // 4. Natural slowdown + maxSpeed (first iteration only)
      if (iter.firstIteration) {
        newDelta = naturalSlowdown(world, newDelta);
        if (newDelta.lengthSqr() > 0.0) {
          const double speed = std::min(newDelta.length(), maxSpeed(world));
          newDelta = normalizeVanilla(newDelta) * speed;
        }
      }
      // 4. Boost track
      if (!iter.hasBoosted && currentState.is(Blocks::POWERED_RAIL) &&
          poweredOf(currentState)) {
        Vec3 boosted = newDelta;
        if (newDelta.length() > 0.01) {
          boosted = normalizeVanilla(newDelta) * (newDelta.length() + 0.06);
        } else {
          Vec3 powerDir{};
          if (shape == RailShape::EastWest) {
            if (isRedstoneConductor(
                    world.getBlock(currentPos.relative(Direction::West))))
              powerDir = {1.0, 0.0, 0.0};
            else if (isRedstoneConductor(
                         world.getBlock(currentPos.relative(Direction::East))))
              powerDir = {-1.0, 0.0, 0.0};
          } else if (shape == RailShape::NorthSouth) {
            if (isRedstoneConductor(
                    world.getBlock(currentPos.relative(Direction::North))))
              powerDir = {0.0, 0.0, 1.0};
            else if (isRedstoneConductor(world.getBlock(
                         currentPos.relative(Direction::South))))
              powerDir = {0.0, 0.0, -1.0};
          }
          if (powerDir.lengthSqr() > 0.0)
            boosted = powerDir * (newDelta.length() + 0.2);
        }
        if (boosted.horizontalDistanceSqr() != newDelta.horizontalDistanceSqr()) {
          iter.hasBoosted = true;
          newDelta = boosted;
        }
      }

      if (iter.firstIteration) {
        iter.movementLeft = newDelta.horizontalDistance();
      } else {
        iter.movementLeft += newDelta.horizontalDistance() -
                             initialStepDeltaMovement.horizontalDistance();
      }
      deltaMovement = newDelta;
      makeStepAlongTrack(world, currentPos, shape, iter.movementLeft);
    } else {
      comeOffTrack(world);
      iter.movementLeft = 0.0;
    }

    const Vec3 stepDelta = position - oldPosition;
    const double stepLength = stepDelta.length();
    if (stepLength > static_cast<double>(1.0e-5f)) {
      if (stepDelta.horizontalDistanceSqr() > static_cast<double>(1.0e-5f)) {
        float yRot =
            180.0f - static_cast<float>(std::atan2(stepDelta.z, stepDelta.x) *
                                        180.0 / std::numbers::pi);
        float xRot =
            (onGround && !onRails)
                ? 0.0f
                : (90.0f -
                   static_cast<float>(
                       std::atan2(stepDelta.horizontalDistance(), stepDelta.y) *
                       180.0 / std::numbers::pi));
        yRot += flipped ? 180.0f : 0.0f;
        xRot *= flipped ? -1.0f : 1.0f;
        setNewBehaviorRotation(yRot, xRot);
      } else if (!onRails && onGround) {
        pitch = 0.0f;
      }
    }
    if (stepLength > static_cast<double>(1.0e-5f) || iter.firstIteration) {
      applyEffectsFromBlocks(world);
    }
  }
}
void Minecart::tickOldBehavior(World &world) {
  applyMinecartGravity(world);
  Pos railPos = currentBlockPosOrRailBelow(world);
  auto state = world.getBlock(railPos);
  onRails = isRailBlock(state);
  if (onRails) {
    moveAlongTrack(world);
    if (state.is(Blocks::ACTIVATOR_RAIL))
      activateMinecart(world, railPos,
                       poweredOf(state));
  } else
    comeOffTrack(world);
  applyEffectsFromBlocks(world);
  pitch = 0;
  double xDiff = oldPosition.x - position.x;
  double zDiff = oldPosition.z - position.z;
  if (xDiff * xDiff + zDiff * zDiff > 0.001) {
    yaw = static_cast<float>(std::atan2(zDiff, xDiff) * 180.0 /
                             std::numbers::pi);
    if (flipped)
      yaw += 180.0f;
  }
  float rotDiff = wrapDegrees(static_cast<double>(yaw) - oldYaw);
  if (rotDiff < -170.0f || rotDiff >= 170.0f) {
    yaw += 180.0f;
    flipped = !flipped;
  }
  yaw = std::fmod(yaw, 360.0f);
  pitch = std::fmod(pitch, 360.0f);
  pushAndPickupEntities(world);
}
void Minecart::comeOffTrack(World &world) {
  double max = maxSpeed(world);
  Vec3 movement = deltaMovement;
  deltaMovement = {clamp(movement.x, -max, max), movement.y,
                   clamp(movement.z, -max, max)};
  if (onGround)
    deltaMovement = deltaMovement * 0.5;
  if (world.minecartImprovements) {
    const Vec3 delta = deltaMovement;
    const Vec3 toPosition = position + delta;
    move(world, delta);
    if (pushAndPickupEntitiesNew(world))
      move(world, toPosition - position);
  } else {
    move(world, deltaMovement);
  }
  if (!onGround)
    deltaMovement = deltaMovement * 0.95;
}
void Minecart::moveAlongTrack(World &world) {
  Pos pos = currentBlockPosOrRailBelow(world);
  auto state = world.getBlock(pos);
  fallDistance = 0;
  double x = position.x, y = position.y, z = position.z;
  auto oldPos = railPos(world, x, y, z);
  y = pos.y;
  bool powerTrack = false, haltTrack = false;
  if (state.is(Blocks::POWERED_RAIL)) {
    powerTrack = poweredOf(state);
    haltTrack = !powerTrack;
  }
  double slideSpeed = 0.0078125;
  if (isInWater(world))
    slideSpeed *= 0.2;
  RailShape shape = railShapeOf(state);
  auto addVelocity = [&](Vec3 v) { deltaMovement += v; };
  switch (shape) {
  case RailShape::AscendingEast:
    addVelocity({-slideSpeed, 0, 0});
    ++y;
    break;
  case RailShape::AscendingWest:
    addVelocity({slideSpeed, 0, 0});
    ++y;
    break;
  case RailShape::AscendingNorth:
    addVelocity({0, 0, slideSpeed});
    ++y;
    break;
  case RailShape::AscendingSouth:
    addVelocity({0, 0, -slideSpeed});
    ++y;
    break;
  default:
    break;
  }
  Vec3 movement = deltaMovement;
  auto exits = railExits(shape);
  Pos exit0 = exits.first, exit1 = exits.second;
  double xD = exit1.x - exit0.x, zD = exit1.z - exit0.z;
  double length = std::sqrt(xD * xD + zD * zD);
  double flip = movement.x * xD + movement.z * zD;
  if (flip < 0) {
    xD = -xD;
    zD = -zD;
  }
  double pow = std::min(2.0, movement.horizontalDistance());
  deltaMovement = {pow * xD / length, movement.y, pow * zD / length};
  if (haltTrack) {
    double speedLength = deltaMovement.horizontalDistance();
    if (speedLength < 0.03)
      deltaMovement = {};
    else
      deltaMovement = deltaMovement.multiply(0.5, 0.0, 0.5);
  }
  double x0 = pos.x + 0.5 + exit0.x * 0.5;
  double z0 = pos.z + 0.5 + exit0.z * 0.5;
  double x1 = pos.x + 0.5 + exit1.x * 0.5;
  double z1 = pos.z + 0.5 + exit1.z * 0.5;
  xD = x1 - x0;
  zD = z1 - z0;
  double progress;
  if (xD == 0)
    progress = z - pos.z;
  else if (zD == 0)
    progress = x - pos.x;
  else {
    double xx = x - x0, zz = z - z0;
    progress = (xx * xD + zz * zD) * 2.0;
  }
  x = x0 + xD * progress;
  z = z0 + zD * progress;
  setPos(x, y, z);
  double scale = isVehicle() ? 0.75 : 1.0;
  double max = maxSpeed(world);
  movement = deltaMovement;
  move(world, {clamp(scale * movement.x, -max, max), 0.0,
               clamp(scale * movement.z, -max, max)});
  if (exit0.y != 0 &&
      static_cast<int>(std::floor(position.x)) - pos.x == exit0.x &&
      static_cast<int>(std::floor(position.z)) - pos.z == exit0.z)
    setPos(position.x, position.y + exit0.y, position.z);
  else if (exit1.y != 0 &&
           static_cast<int>(std::floor(position.x)) - pos.x == exit1.x &&
           static_cast<int>(std::floor(position.z)) - pos.z == exit1.z)
    setPos(position.x, position.y + exit1.y, position.z);
  deltaMovement = naturalSlowdown(world, deltaMovement);
  auto newPos = railPos(world, position.x, position.y, position.z);
  if (newPos && oldPos) {
    double speed = (oldPos->y - newPos->y) * 0.05;
    double otherPow = deltaMovement.horizontalDistance();
    if (otherPow > 0)
      deltaMovement =
          deltaMovement.multiply((otherPow + speed) / otherPow, 1.0,
                                 (otherPow + speed) / otherPow);
    setPos(position.x, newPos->y, position.z);
  }
  int xn = static_cast<int>(std::floor(position.x));
  int zn = static_cast<int>(std::floor(position.z));
  if (xn != pos.x || zn != pos.z) {
    double otherPow = deltaMovement.horizontalDistance();
    deltaMovement = {otherPow * (xn - pos.x), deltaMovement.y,
                     otherPow * (zn - pos.z)};
  }
  if (powerTrack) {
    double speedLength = deltaMovement.horizontalDistance();
    if (speedLength > 0.01)
      deltaMovement +=
          Vec3{deltaMovement.x / speedLength * 0.06, 0,
               deltaMovement.z / speedLength * 0.06};
    else {
      double dx = deltaMovement.x, dz = deltaMovement.z;
      if (shape == RailShape::EastWest) {
        if (isRedstoneConductor(world.getBlock(pos.relative(Direction::West))))
          dx = 0.02;
        else if (isRedstoneConductor(world.getBlock(pos.relative(Direction::East))))
          dx = -0.02;
      } else if (shape == RailShape::NorthSouth) {
        if (isRedstoneConductor(world.getBlock(pos.relative(Direction::North))))
          dz = 0.02;
        else if (isRedstoneConductor(world.getBlock(pos.relative(Direction::South))))
          dz = -0.02;
      }
      deltaMovement = {dx, deltaMovement.y, dz};
    }
  }
}
std::optional<Vec3> Minecart::railPos(World &world, double x, double y,
                                      double z) const {
  int xt = static_cast<int>(std::floor(x));
  int yt = static_cast<int>(std::floor(y));
  int zt = static_cast<int>(std::floor(z));
  if (isRailBlock(world.getBlock({xt, yt - 1, zt})))
    --yt;
  auto state = world.getBlock({xt, yt, zt});
  if (!isRailBlock(state))
    return std::nullopt;
  RailShape shape = railShapeOf(state);
  auto exits = railExits(shape);
  Pos exit0 = exits.first, exit1 = exits.second;
  double x0 = xt + 0.5 + exit0.x * 0.5;
  double y0 = yt + 0.0625 + exit0.y * 0.5;
  double z0 = zt + 0.5 + exit0.z * 0.5;
  double x1 = xt + 0.5 + exit1.x * 0.5;
  double y1 = yt + 0.0625 + exit1.y * 0.5;
  double z1 = zt + 0.5 + exit1.z * 0.5;
  double xD = x1 - x0;
  double yD = (y1 - y0) * 2.0;
  double zD = z1 - z0;
  double progress;
  if (xD == 0)
    progress = z - zt;
  else if (zD == 0)
    progress = x - xt;
  else {
    double xx = x - x0, zz = z - z0;
    progress = (xx * xD + zz * zD) * 2.0;
  }
  x = x0 + xD * progress;
  y = y0 + yD * progress;
  z = z0 + zD * progress;
  if (yD < 0)
    y += 1.0;
  else if (yD > 0)
    y += 0.5;
  return Vec3{x, y, z};
}
void Minecart::activateMinecart(World &, Pos, bool powered) {
  if (!isRideable())
    return;
  if (powered) {
    if (isVehicle())
      ejectPassengers();
    if (hurtTime == 0) {
      hurtDir = -hurtDir;
      hurtTime = 10;
      damage = 50.0f;
      hurtMarked = true;
    }
  }
}
void Minecart::pushAndPickupEntities(World &world) {
  const Aabb hitbox = boundingBox().inflate(0.2f, 0.0, 0.2f);
  std::vector<Entity *> candidates;
  if (isRideable() && deltaMovement.horizontalDistanceSqr() >= 0.01) {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(EntitySectionFlag::Pushable) |
        static_cast<std::uint8_t>(EntitySectionFlag::Minecart);
    world.forEachEntityInFlags(hitbox, mask, [&](Entity &entity) {
      if (&entity != this && world.isEntityPushableBy(*this, entity)) {
        candidates.push_back(&entity);
      }
    });
    for (Entity *entity : candidates) {
      if (!entity || entity->isRemoved())
        continue;
      if (!isVehicle() && isEligibleForMinecartPickup(*entity)) {
        entity->startRiding(*this);
      } else {
        entity->push(*this);
      }
    }
  } else {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(EntitySectionFlag::Minecart);
    world.forEachEntityInFlags(hitbox, mask, [&](Entity &entity) {
      if (&entity != this && !entity.isRemoved() && !hasPassenger(entity) &&
          entity.isPushable() && entity.isMinecart()) {
        candidates.push_back(&entity);
      }
    });
    for (Entity *entity : candidates) {
      if (!entity || entity->isRemoved())
        continue;
      entity->push(*this);
    }
  }
}

AbstractMinecartContainer::AbstractMinecartContainer(World &world, Vec3 pos,
                                                     std::string typeName,
                                                     int size)
    : Minecart(world, pos, std::move(typeName)), items_(size) {}

const ItemStack &AbstractMinecartContainer::getContainerItem(int slot) const {
  static const ItemStack kEmpty;
  if (slot < 0 || slot >= static_cast<int>(items_.size()))
    return kEmpty;
  return items_[static_cast<std::size_t>(slot)];
}

void AbstractMinecartContainer::setContainerItem(int slot, ItemStack stack) {
  if (slot >= 0 && slot < static_cast<int>(items_.size()))
    items_[static_cast<std::size_t>(slot)] = std::move(stack);
}

ItemStack AbstractMinecartContainer::removeContainerItem(int slot, int count) {
  if (slot < 0 || slot >= static_cast<int>(items_.size()) || count <= 0)
    return {};
  auto &s = items_[static_cast<std::size_t>(slot)];
  if (s.empty())
    return {};
  const int take = std::min(count, s.count);
  ItemStack out = s;
  out.count = take;
  s.count -= take;
  if (s.count <= 0)
    s = {};
  return out;
}

void AbstractMinecartContainer::setContainerChanged(World &) {}

bool AbstractMinecartContainer::hasPendingLootTable() const {
  if (!extraNbt || !extraNbt->isCompound())
    return false;
  const nbt::Tag *lt = extraNbt->get("LootTable");
  return lt && lt->isString() && !lt->asStringView().empty();
}

Vec3 AbstractMinecartContainer::naturalSlowdown(World &world, Vec3 movement) {
  float keep = 0.98f;
  if (!hasPendingLootTable()) {
    const int emptiness = 15 - comparatorSignal();
    keep += static_cast<float>(emptiness) * 0.001f;
  }
  if (isInWater(world))
    keep *= 0.95f;
  return movement.multiply(static_cast<double>(keep), 0.0,
                           static_cast<double>(keep));
}

void AbstractMinecartContainer::onDestroyDrop(World &world) {
  Minecart::onDestroyDrop(world);
  if (!world.rules.entityDrops)
    return;
  for (const auto &s : items_)
    if (!s.empty())
      spawnAtLocation(world, s);
}

MinecartChest::MinecartChest(World &world, Vec3 pos)
    : AbstractMinecartContainer(world, pos, "minecraft:chest_minecart", 27) {}

MinecartHopper::MinecartHopper(World &world, Vec3 pos)
    : AbstractMinecartContainer(world, pos, "minecraft:hopper_minecart", 5) {}

void MinecartHopper::activateMinecart(World &, Pos, bool powered) {
  enabled = !powered;
}

void MinecartHopper::makeStepAlongTrack(World &world, Pos pos, RailShape shape,
                                        double &movementLeft) {
  Minecart::makeStepAlongTrack(world, pos, shape, movementLeft);
  tryConsumeItems(world);
}

void MinecartHopper::tick(World &world) {
  consumedItemThisFrame_ = false;
  Minecart::tick(world);
  tryConsumeItems(world);
}

void MinecartHopper::tryConsumeItems(World &world) {
  if (!isRemoved() && enabled && !consumedItemThisFrame_ &&
      suckInItems(world)) {
    consumedItemThisFrame_ = true;
  }
}

bool MinecartHopper::suckInItems(World &world) {
  if (isContainerFull())
    return false;
  const Pos abovePos{static_cast<int>(std::floor(position.x)),
                     static_cast<int>(std::floor(position.y + 1.0 + 0.5)),
                     static_cast<int>(std::floor(position.z))};
  if (ResolvedContainerView src =
          resolveContainerView(world, abovePos, true, true);
      src.valid()) {
    auto tryTakeSlot = [&](int slot) -> bool {
      const int firstSize = src.first->containerSize();
      ContainerBlockEntity &be = slot < firstSize ? *src.first : *src.second;
      const int localSlot = slot < firstSize ? slot : slot - firstSize;
      const ItemStack original = be.getItem(localSlot);
      if (original.empty() ||
          !canMinecartHopperTakeThroughDown(be, original, localSlot)) {
        return false;
      }
      ItemStack single = be.removeItem(localSlot, 1);
      ItemStack rem = addItemToContainer(world, single);
      if (rem.empty()) {
        be.setChanged(world);
        return true;
      }
      be.setItem(localSlot, original);
      return false;
    };
    if (src.first && !src.second &&
        AbstractFurnaceBlockEntity::matchesType(src.first->type)) {
      static constexpr std::array<int, 2> kFurnaceSlotsForDown{2, 1};
      for (int slot : kFurnaceSlotsForDown) {
        if (tryTakeSlot(slot))
          return true;
      }
      return false;
    }
    if (src.first && !src.second &&
        src.first->type == BlockEntityType::BrewingStand) {
      static constexpr std::array<int, 4> kBrewingSlotsForDown{0, 1, 2, 3};
      for (int slot : kBrewingSlotsForDown) {
        if (tryTakeSlot(slot))
          return true;
      }
      return false;
    }
    const int size = src.size();
    for (int i = 0; i < size; ++i) {
      if (tryTakeSlot(i))
        return true;
    }
    return false;
  }
  const Aabb suckBox = boundingBox().inflate(0.25, 0.0, 0.25);
  bool sucked = false;
  world.forEachEntityInFlags(
      suckBox, static_cast<std::uint8_t>(EntitySectionFlag::Item),
      [&](Entity &e) -> bool {
        if (!e.isItemEntity() || e.isRemoved())
          return true;
        auto &itemEnt = static_cast<ItemEntity &>(e);
        if (itemEnt.item.empty())
          return true;
        ItemStack rem = addItemToContainer(world, itemEnt.item);
        if (rem.count != itemEnt.item.count) {
          if (rem.empty())
            itemEnt.discard();
          else
            itemEnt.item = rem;
          sucked = true;
          return false;
        }
        return true;
      });
  return sucked;
}

MinecartTNT::MinecartTNT(World &world, Vec3 pos)
    : Minecart(world, pos, "minecraft:tnt_minecart") {}

MinecartTNT::~MinecartTNT() = default;

void MinecartTNT::primeFuse() {
  fuse = 80;
}

void MinecartTNT::primeFuse(World &world) { primeFuse(world, nullptr); }

void MinecartTNT::primeFuse(World &world, const DamageSource *source) {
  if (!world.rules.tntExplodes)
    return;
  fuse = 80;
  // Matches MinecartTNT.primeFuse (MinecartTNT.java:155-157): retain the full
  // ignition DamageSource and keep the causing entity alive through the fuse.
  if (source != nullptr && !ignitionSource_) {
    // The cart itself is already recorded as the direct entity.
    if (source->causingEntity != nullptr && source->causingEntity != this) {
      ignitionCausingEntity_ = source->causingEntity->weak_from_this().lock();
    } else {
      ignitionCausingEntity_.reset();
    }
    ignitionSource_ = std::make_unique<DamageSource>(DamageSource::fromKind(
        DamageKind::Explosion, ignitionCausingEntity_.get(), this));
  }
  world.broadcastEntityEvent(*this, EntityEvent::EatGrass);
  if (!isSilent()) {
    world.playSound("minecraft:entity.tnt.primed", SoundSource::Blocks, position,
                    1.0f, 1.0f);
  }
}

void MinecartTNT::activateMinecart(World &world, Pos, bool powered) {
  if (powered && fuse < 0)
    primeFuse(world, nullptr);
}

void MinecartTNT::explode(World &world, double speedSqr,
                          const DamageSource *overrideSource) {
  if (!world.rules.tntExplodes) {
    if (isPrimed())
      discard();
    return;
  }
  const double clampedSpeed = std::min(std::sqrt(speedSqr), 5.0);
  const float power =
      explosionPowerBase +
      explosionSpeedFactor *
          static_cast<float>(world.random.nextDouble() * 1.5 * clampedSpeed);
  const DamageSource *effectiveSource =
      overrideSource ? overrideSource : ignitionSource_.get();
  // 源码对照 `MinecartTNT.java:103-123, 171-189`：仅当已点燃（`isPrimed()` 即 `fuse > -1`）时保护铁轨及其下方支撑方块；
  // 未点燃的高速碰撞/摔落瞬爆不会置 `fuse = 0`，因此会正常炸毁铁轨。
  world.explode(this, position, power, false, effectiveSource,
                ExplosionInteraction::Tnt);
  ignitionSource_.reset();
  ignitionCausingEntity_.reset();
  discard();
}

float MinecartTNT::getBlockExplosionResistance(const World &world, Pos pos,
                                               const BlockState &state,
                                               const FluidState &fluid,
                                               float resistance) const {
  // 源码对照 `MinecartTNT.java:176-182`：已点燃时铁轨及铁轨正下方方块爆炸抗性视为 0.0F，
  // 让冲击波继续穿透而不阻挡爆炸射线。
  if (isPrimed() &&
      (isRailBlock(state) ||
       isRailBlock(world.getBlock(pos.relative(Direction::Up))))) {
    return 0.0f;
  }
  return Minecart::getBlockExplosionResistance(world, pos, state, fluid,
                                               resistance);
}

bool MinecartTNT::shouldBlockExplode(const World &world, Pos pos,
                                     const BlockState &state,
                                     float power) const {
  // 源码对照 `MinecartTNT.java:185-189`：已点燃时铁轨及铁轨正下方方块不被爆炸破坏。
  if (isPrimed() &&
      (isRailBlock(state) ||
       isRailBlock(world.getBlock(pos.relative(Direction::Up))))) {
    return false;
  }
  return Minecart::shouldBlockExplode(world, pos, state, power);
}

void MinecartTNT::tick(World &world) {
  Minecart::tick(world);
  if (fuse > 0) {
    --fuse;
  } else if (fuse == 0) {
    explode(world, deltaMovement.horizontalDistanceSqr());
    return;
  }
  if (horizontalCollision) {
    const double speedSqr = deltaMovement.horizontalDistanceSqr();
    if (speedSqr >= 0.01)
      explode(world, speedSqr);
  }
}

bool MinecartTNT::hurtServer(World &world, const DamageSource &source,
                             float amount) {
  if (auto *arrow = dynamic_cast<AbstractArrow *>(source.directEntity);
      arrow && arrow->isOnFire()) {
    const DamageSource explosionSource =
        DamageSource::fromKind(DamageKind::Explosion, source.causingEntity, this);
    explode(world, arrow->deltaMovement.lengthSqr(), &explosionSource);
  }
  if (isRemoved())
    return true;
  if (invulnerable && !source.bypassesInvulnerability &&
      !source.isCreativePlayer)
    return false;
  hurtDir = -hurtDir;
  hurtTime = 10;
  hurtMarked = true;
  damage += amount * 10.0f;
  world.gameEvent(GameEventId::EntityDamage, position,
                  GameEventContext::of(source.causingEntity));
  const bool creativePlayer = source.isCreativePlayer;
  const bool ignites = damageSourceIgnitesTnt(source);
  if ((creativePlayer || !(damage > 40.0f)) && !ignites) {
    if (creativePlayer)
      discard();
  } else {
    const double speedSqr = deltaMovement.horizontalDistanceSqr();
    if (!ignites && !(speedSqr >= static_cast<double>(0.01f))) {
      ejectPassengers();
      onDestroyDrop(world);
      discard();
    } else if (fuse < 0) {
      primeFuse(world, &source);
      fuse = world.random.nextInt(20) + world.random.nextInt(20);
    }
  }
  return true;
}

bool MinecartTNT::hurt(World &world, DamageKind kind, float amount) {
  return hurtServer(world, DamageSource::fromKind(kind), amount);
}

bool MinecartTNT::causeFallDamage(World &world, double fallDist, float,
                                  DamageKind) {
  if (fallDist >= 3.0) {
    const double power = fallDist / 10.0;
    explode(world, power * power);
  }
  return false;
}

MinecartFurnace::MinecartFurnace(World &world, Vec3 pos)
    : Minecart(world, pos, "minecraft:furnace_minecart") {
  entityData_.define(kDataFuelId, EntityDataSerializer::Boolean, false);
}

void MinecartFurnace::syncDataFields() {
  Minecart::syncDataFields();
  entityData_.set(kDataFuelId, fuel > 0);
}

void MinecartFurnace::tick(World &world) {
  Minecart::tick(world);
  if (fuel > 0)
    --fuel;
  if (fuel <= 0)
    pushForce = {};
  syncDataFields();
}

double MinecartFurnace::maxSpeed(World &world) const {
  return isInWater(world) ? Minecart::maxSpeed(world) * 0.75
                          : Minecart::maxSpeed(world) * 0.5;
}

Vec3 MinecartFurnace::naturalSlowdown(World &world, Vec3 movement) {
  Vec3 next;
  if (pushForce.lengthSqr() > 1.0e-7) {
    if (pushForce.horizontalDistanceSqr() > 1.0e-4 &&
        movement.horizontalDistanceSqr() > 0.001) {
      pushForce =
          normalizeVanilla(projectedOn(pushForce, movement)) * pushForce.length();
    }
    next = movement.multiply(0.8, 0.0, 0.8) + pushForce;
    if (isInWater(world))
      next = next * 0.1;
  } else {
    next = movement.multiply(0.98, 0.0, 0.98);
  }
  return Minecart::naturalSlowdown(world, next);
}

bool MinecartFurnace::addFuel(Vec3 interactingPos, const std::string &itemId) {
  if ((itemId == "minecraft:coal" || itemId == "minecraft:charcoal") &&
      fuel + 3600 <= 32000) {
    fuel += 3600;
    if (fuel > 0) {
      const Vec3 d = position - interactingPos;
      pushForce = {d.x, 0.0, d.z};
    }
    syncDataFields();
    return true;
  }
  return false;
}

bool Minecart::interact(World &, ServerPlayer &player) {
  if (!isRideable() || isVehicle())
    return false;
  return player.startRiding(*this);
}

void Minecart::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "DisplayOffset", intTag(3, displayOffset));
  addTag(compound, "FlippedRotation", intTag(1, flipped ? 1 : 0));
  addTag(compound, "HasTicked", intTag(1, firstTick ? 1 : 0));
  if (customDisplayBlock.has_value())
    addTag(compound, "DisplayState", encodeBlockStateTag(*customDisplayBlock));
}

void Minecart::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (auto dOff = integerField(compound, "DisplayOffset"))
    displayOffset = static_cast<int>(*dOff);
  if (auto fl = integerField(compound, "FlippedRotation"))
    flipped = *fl != 0;
  if (auto ht = integerField(compound, "HasTicked"))
    firstTick = *ht != 0;
  if (const nbt::Tag *ds = field(compound, "DisplayState")) {
    BlockState custom;
    if (decodeBlockStateTag(*ds, custom))
      customDisplayBlock = custom;
  }
}

bool Minecart::readAdditionalSaveDataChecked(World &world,
                                             const nbt::Tag &compound,
                                             bool &unsupported,
                                             std::string &error) {
  (void)world;
  using namespace entity_nbt;
  if (const nbt::Tag *ds = field(compound, "DisplayState")) {
    BlockState custom;
    if (!decodeBlockStateTag(*ds, custom)) {
      unsupported = true;
      error = "unsupported minecart DisplayState";
      return false;
    }
  }
  Minecart::readAdditionalSaveData(compound);
  return true;
}

namespace {

template <typename T>
void minecartShuffleList(std::vector<T> &list, LootRng &rng) {
  for (int i = static_cast<int>(list.size()); i > 1; --i) {
    const int j = rng.nextInt(i);
    std::swap(list[static_cast<std::size_t>(i - 1)],
              list[static_cast<std::size_t>(j)]);
  }
}

void shuffleAndSplitMinecartItems(std::vector<ItemStack> &result,
                                  int availableSlots, LootRng &rng) {
  std::vector<ItemStack> splittable;
  std::vector<ItemStack> singletons;
  singletons.reserve(result.size());
  for (auto &stack : result) {
    if (stack.empty())
      continue;
    if (stack.count > 1)
      splittable.push_back(std::move(stack));
    else
      singletons.push_back(std::move(stack));
  }
  result = std::move(singletons);

  while (availableSlots - static_cast<int>(result.size()) -
                 static_cast<int>(splittable.size()) >
             0 &&
         !splittable.empty()) {
    const int pick = rng.nextInt(static_cast<std::int32_t>(splittable.size()));
    ItemStack chosen = std::move(splittable[static_cast<std::size_t>(pick)]);
    splittable.erase(splittable.begin() + pick);

    const int maxHalf = std::max(1, chosen.count / 2);
    const int remove = rng.nextIntBetweenInclusive(1, maxHalf);
    ItemStack copy = chosen;
    copy.count = remove;
    chosen.count -= remove;

    if (chosen.count > 1 && rng.nextBoolean())
      splittable.push_back(std::move(chosen));
    else if (!chosen.empty())
      result.push_back(std::move(chosen));

    if (copy.count > 1 && rng.nextBoolean())
      splittable.push_back(std::move(copy));
    else if (!copy.empty())
      result.push_back(std::move(copy));
  }

  for (auto &rem : splittable) {
    if (!rem.empty())
      result.push_back(std::move(rem));
  }
  minecartShuffleList(result, rng);
}

void storePendingMinecartLoot(Entity &ent, std::string_view lootTableId,
                              std::optional<std::int64_t> lootSeed) {
  if (!ent.extraNbt || !ent.extraNbt->isCompound())
    ent.extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
  entity_nbt::addTag(*ent.extraNbt, "LootTable",
                     entity_nbt::strTag(lootTableId));
  if (lootSeed.has_value())
    entity_nbt::addTag(*ent.extraNbt, "LootTableSeed",
                       entity_nbt::intTag(4, *lootSeed));
  else
    ent.extraNbt->asCompound().erase("LootTableSeed");
}

void clearPendingMinecartLoot(Entity &ent) {
  if (!ent.extraNbt || !ent.extraNbt->isCompound())
    return;
  auto &comp = ent.extraNbt->asCompound();
  comp.erase("LootTable");
  comp.erase("LootTableSeed");
  if (comp.empty())
    ent.extraNbt.reset();
}

void fillMinecartWithLootTable(AbstractMinecartContainer &container,
                               World &world, const LootTable &table,
                               std::int64_t lootSeed) {
  LootParams params;
  params.world = &world;
  params.origin = container.position;
  params.thisEntity = &container;
  LootContext context =
      LootContext::Builder(params)
          .withOptionalRandomSeed(lootSeed)
          .create(table.randomSequence.has_value()
                      ? std::optional<std::string_view>(*table.randomSequence)
                      : std::nullopt);
  std::vector<ItemStack> itemStacks = table.getRandomItems(context);
  LootRng &rng = context.random();

  const int size = container.containerSize();
  std::vector<int> availableSlots;
  availableSlots.reserve(static_cast<std::size_t>(size));
  for (int i = 0; i < size; ++i) {
    if (container.getContainerItem(i).empty())
      availableSlots.push_back(i);
  }
  minecartShuffleList(availableSlots, rng);
  shuffleAndSplitMinecartItems(
      itemStacks, static_cast<int>(availableSlots.size()), rng);

  for (auto &stack : itemStacks) {
    if (availableSlots.empty())
      break;
    const int slot = availableSlots.back();
    availableSlots.pop_back();
    if (stack.empty())
      container.setContainerItem(slot, ItemStack{});
    else
      container.setContainerItem(slot, std::move(stack));
  }
}

} // namespace

void AbstractMinecartContainer::addAdditionalSaveData(
    nbt::Tag &compound) const {
  Minecart::addAdditionalSaveData(compound);
  if (extraNbt && extraNbt->isCompound()) {
    if (const nbt::Tag *lt = extraNbt->get("LootTable");
        lt && lt->isString() && !lt->asStringView().empty()) {
      entity_nbt::addTag(compound, "LootTable", *lt);
      if (const nbt::Tag *ls = extraNbt->get("LootTableSeed");
          ls && ls->isInt()) {
        entity_nbt::addTag(compound, "LootTableSeed", *ls);
      }
      return;
    }
  }
  entity_nbt::encodeContainerItems(compound, *this);
}

void AbstractMinecartContainer::readAdditionalSaveData(
    const nbt::Tag &compound) {
  Minecart::readAdditionalSaveData(compound);
  if (const nbt::Tag *lt = entity_nbt::field(compound, "LootTable");
      lt && lt->isString() && !lt->asStringView().empty()) {
    storePendingMinecartLoot(*this, lt->asStringView(),
                             entity_nbt::integerField(compound, "LootTableSeed"));
    return;
  }
  clearPendingMinecartLoot(*this);
  std::string ignored;
  entity_nbt::decodeContainerItems(compound, *this, nullptr, ignored);
}

bool AbstractMinecartContainer::readAdditionalSaveDataChecked(
    World &world, const nbt::Tag &compound, bool &unsupported,
    std::string &error) {
  if (!Minecart::readAdditionalSaveDataChecked(world, compound, unsupported,
                                               error))
    return false;
  if (const nbt::Tag *lt = entity_nbt::field(compound, "LootTable")) {
    if (!lt->isString()) {
      unsupported = false;
      error = "container entity LootTable must be TAG_String";
      return false;
    }
    const auto seedOpt = entity_nbt::integerField(compound, "LootTableSeed");
    if (entity_nbt::field(compound, "LootTableSeed") && !seedOpt.has_value()) {
      unsupported = false;
      error = "container entity LootTableSeed must be an integer tag";
      return false;
    }
    const std::string_view tableId = lt->asStringView();
    if (!tableId.empty()) {
      if (const LootTable *table = world.lootTables().find(tableId)) {
        clearPendingMinecartLoot(*this);
        for (int i = 0; i < containerSize(); ++i)
          setContainerItem(i, ItemStack{});
        fillMinecartWithLootTable(*this, world, *table, seedOpt.value_or(0));
        setContainerChanged(world);
        return true;
      }
      storePendingMinecartLoot(*this, tableId, seedOpt);
      if (!entity_nbt::decodeContainerItems(compound, *this, &world, error)) {
        unsupported = false;
        return false;
      }
      return true;
    }
  }
  clearPendingMinecartLoot(*this);
  if (!entity_nbt::decodeContainerItems(compound, *this, &world, error)) {
    unsupported = false;
    return false;
  }
  return true;
}

void MinecartHopper::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractMinecartContainer::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Enabled",
                     entity_nbt::intTag(1, enabled ? 1 : 0));
}

void MinecartHopper::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractMinecartContainer::readAdditionalSaveData(compound);
  if (auto en = entity_nbt::integerField(compound, "Enabled"))
    enabled = *en != 0;
}

bool MinecartHopper::readAdditionalSaveDataChecked(World &world,
                                                   const nbt::Tag &compound,
                                                   bool &unsupported,
                                                   std::string &error) {
  if (!AbstractMinecartContainer::readAdditionalSaveDataChecked(
          world, compound, unsupported, error))
    return false;
  if (auto en = entity_nbt::integerField(compound, "Enabled"))
    enabled = *en != 0;
  return true;
}

void MinecartTNT::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Minecart::addAdditionalSaveData(compound);
  addTag(compound, "fuse", intTag(3, fuse));
  addTag(compound, "explosion_power", realTag(5, explosionPowerBase));
  addTag(compound, "explosion_speed_factor", realTag(5, explosionSpeedFactor));
}

void MinecartTNT::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Minecart::readAdditionalSaveData(compound);
  if (auto f = integerField(compound, "fuse"))
    fuse = static_cast<int>(*f);
  if (auto p = realField(compound, "explosion_power"))
    explosionPowerBase = static_cast<float>(*p);
  if (auto sf = realField(compound, "explosion_speed_factor"))
    explosionSpeedFactor = static_cast<float>(*sf);
}

bool MinecartTNT::readAdditionalSaveDataChecked(World &world,
                                                const nbt::Tag &compound,
                                                bool &unsupported,
                                                std::string &error) {
  if (!Minecart::readAdditionalSaveDataChecked(world, compound, unsupported,
                                               error))
    return false;
  using namespace entity_nbt;
  if (auto f = integerField(compound, "fuse"))
    fuse = static_cast<int>(*f);
  if (auto p = realField(compound, "explosion_power"))
    explosionPowerBase = static_cast<float>(*p);
  if (auto sf = realField(compound, "explosion_speed_factor"))
    explosionSpeedFactor = static_cast<float>(*sf);
  return true;
}

void MinecartFurnace::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Minecart::addAdditionalSaveData(compound);
  addTag(compound, "Fuel", intTag(2, fuel));
  addTag(compound, "PushX", realTag(6, pushForce.x));
  addTag(compound, "PushZ", realTag(6, pushForce.z));
}

void MinecartFurnace::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Minecart::readAdditionalSaveData(compound);
  if (auto fu = integerField(compound, "Fuel"))
    fuel = static_cast<int>(*fu);
  auto px = realField(compound, "PushX");
  auto pz = realField(compound, "PushZ");
  if (px || pz)
    pushForce = {px.value_or(0.0), 0.0, pz.value_or(0.0)};
}

bool MinecartFurnace::readAdditionalSaveDataChecked(World &world,
                                                    const nbt::Tag &compound,
                                                    bool &unsupported,
                                                    std::string &error) {
  if (!Minecart::readAdditionalSaveDataChecked(world, compound, unsupported,
                                               error))
    return false;
  using namespace entity_nbt;
  if (auto fu = integerField(compound, "Fuel"))
    fuel = static_cast<int>(*fu);
  auto px = realField(compound, "PushX");
  auto pz = realField(compound, "PushZ");
  if (px || pz)
    pushForce = {px.value_or(0.0), 0.0, pz.value_or(0.0)};
  return true;
}

namespace {

bool cmdTagHasText(const nbt::Tag &tag) {
  if (tag.isString())
    return !tag.asStringView().empty();
  return tag.isCompound() && !tag.asCompound().empty();
}

std::string cmdOutputPlainText(const std::optional<nbt::Tag> &tag) {
  if (!tag)
    return {};
  if (tag->isString())
    return tag->asString();
  if (tag->isCompound()) {
    if (const nbt::Tag *text = tag->get("text"); text && text->isString())
      return text->asString();
  }
  return {};
}

bool isCaseInsensitiveSearge(std::string_view cmd) noexcept {
  constexpr std::string_view kSearge = "Searge";
  if (cmd.size() != kSearge.size())
    return false;
  for (std::size_t i = 0; i < cmd.size(); ++i) {
    char c = cmd[i];
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
    char d = kSearge[i];
    if (d >= 'A' && d <= 'Z')
      d = static_cast<char>(d - 'A' + 'a');
    if (c != d)
      return false;
  }
  return true;
}

} // namespace

MinecartCommandBlock::MinecartCommandBlock(World &world, Vec3 pos)
    : Minecart(world, pos, "minecraft:command_block_minecart") {
  entityData_.define(kDataCommandNameId, EntityDataSerializer::String,
                     std::string{});
  entityData_.define(kDataLastOutputId, EntityDataSerializer::Component,
                     std::string{});
}

void MinecartCommandBlock::syncDataFields() {
  Minecart::syncDataFields();
  entityData_.set(kDataCommandNameId, command);
  entityData_.set(kDataLastOutputId, cmdOutputPlainText(lastOutput));
}

void MinecartCommandBlock::onSyncedDataUpdated(std::uint8_t id) {
  Minecart::onSyncedDataUpdated(id);
  if (id == kDataLastOutputId) {
    const std::string text = entityData_.get<std::string>(kDataLastOutputId);
    if (text.empty())
      lastOutput.reset();
    else
      lastOutput = nbt::Tag::makeString(text);
  } else if (id == kDataCommandNameId) {
    command = entityData_.get<std::string>(kDataCommandNameId);
  }
}

bool MinecartCommandBlock::performCommand(World &world) {
  if (world.gameTime() == lastExecution)
    return false;
  if (isCaseInsensitiveSearge(command)) {
    lastOutput = nbt::Tag::makeString("#itzlipofutzli");
    successCount = 1;
    syncDataFields();
    return true;
  }
  successCount = 0;
  if (world.rules.commandBlocksWork && !command.empty()) {
    if (trackOutput)
      lastOutput.reset();
    if (world.commandBlockExecutor) {
      CommandBlockExecution out;
      if (world.commandBlockExecutor(world, position, yaw, command, 2, out)) {
        successCount = out.successCount;
        if (trackOutput && out.hasLastOutput)
          lastOutput = nbt::Tag::makeString(out.lastOutput);
      }
    }
  }
  if (updateLastExecution)
    lastExecution = world.gameTime();
  else
    lastExecution = -1;
  syncDataFields();
  return true;
}

void MinecartCommandBlock::activateMinecart(World &world, Pos, bool powered) {
  if (powered && tickCount - lastActivated_ >= kActivationDelay) {
    performCommand(world);
    lastActivated_ = tickCount;
  }
}

void MinecartCommandBlock::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  Minecart::addAdditionalSaveData(compound);
  addTag(compound, "Command", strTag(command));
  addTag(compound, "SuccessCount", intTag(3, successCount));
  if (customName)
    addTag(compound, "CustomName", *customName);
  addTag(compound, "TrackOutput", intTag(1, trackOutput ? 1 : 0));
  if (trackOutput && lastOutput)
    addTag(compound, "LastOutput", *lastOutput);
  addTag(compound, "UpdateLastExecution",
         intTag(1, updateLastExecution ? 1 : 0));
  if (updateLastExecution && lastExecution != -1)
    addTag(compound, "LastExecution", intTag(4, lastExecution));
}

void MinecartCommandBlock::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  Minecart::readAdditionalSaveData(compound);
  if (const nbt::Tag *cmd = field(compound, "Command"); cmd && cmd->isString())
    command = cmd->asString();
  else
    command.clear();
  if (auto sc = integerField(compound, "SuccessCount"))
    successCount = static_cast<int>(*sc);
  else
    successCount = 0;
  customName.reset();
  if (const nbt::Tag *cn = field(compound, "CustomName");
      cn && cmdTagHasText(*cn)) {
    customName = *cn;
  }
  if (auto to = integerField(compound, "TrackOutput"))
    trackOutput = *to != 0;
  else
    trackOutput = true;
  lastOutput.reset();
  if (trackOutput) {
    if (const nbt::Tag *lo = field(compound, "LastOutput");
        lo && cmdTagHasText(*lo)) {
      lastOutput = *lo;
    }
  }
  if (auto ule = integerField(compound, "UpdateLastExecution"))
    updateLastExecution = *ule != 0;
  else
    updateLastExecution = true;
  if (updateLastExecution) {
    if (auto le = integerField(compound, "LastExecution"))
      lastExecution = *le;
    else
      lastExecution = -1;
  } else {
    lastExecution = -1;
  }
  syncDataFields();
}

bool MinecartCommandBlock::readAdditionalSaveDataChecked(
    World &world, const nbt::Tag &compound, bool &unsupported,
    std::string &error) {
  if (!Minecart::readAdditionalSaveDataChecked(world, compound, unsupported,
                                               error))
    return false;
  readAdditionalSaveData(compound);
  return true;
}

namespace {

const nbt::Tag *pickSpawnerPotential(World &world, const nbt::Tag &potentials) {
  if (!potentials.isList() || potentials.asList().empty())
    return nullptr;
  const auto &entries = potentials.asList();
  std::vector<int> weights;
  weights.reserve(entries.size());
  int totalWeight = 0;
  for (const nbt::Tag &entry : entries) {
    int weight = 1;
    if (entry.isCompound()) {
      if (const nbt::Tag *w = entry.get("weight"); w && w->isInteger())
        weight = static_cast<int>(w->asNumber());
    }
    weights.push_back(std::max(weight, 0));
    totalWeight += weights.back();
  }
  if (totalWeight <= 0)
    return nullptr;
  int roll = world.random.nextInt(totalWeight);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (roll < weights[i]) {
      const nbt::Tag &entry = entries[i];
      if (entry.isCompound()) {
        if (const nbt::Tag *data = entry.get("data"))
          return data;
      }
      return &entry;
    }
    roll -= weights[i];
  }
  return nullptr;
}

std::string spawnerEntityIdOf(const std::optional<nbt::Tag> &spawnData) {
  if (!spawnData || !spawnData->isCompound())
    return {};
  if (const nbt::Tag *entity = spawnData->get("entity");
      entity && entity->isCompound()) {
    if (const nbt::Tag *id = entity->get("id"); id && id->isString())
      return std::string(id->asStringView());
  }
  return {};
}

const nbt::Tag *extractMinecartSpawnerEntityTag(const nbt::Tag &spawnData) {
  if (!spawnData.isCompound())
    return nullptr;
  if (const nbt::Tag *entity = spawnData.get("entity");
      entity && entity->isCompound()) {
    return entity;
  }
  if (spawnData.get("id") != nullptr)
    return &spawnData;
  return nullptr;
}

std::optional<Vec3> minecartSpawnerExplicitPos(const nbt::Tag &spawnData) {
  const nbt::Tag *pos = nullptr;
  if (const nbt::Tag *entity = extractMinecartSpawnerEntityTag(spawnData))
    pos = entity->get("Pos");
  if (!pos && spawnData.isCompound())
    pos = spawnData.get("Pos");
  if (!pos || !pos->isList() || pos->asList().size() < 3)
    return std::nullopt;
  const auto coord = [](const nbt::Tag &v) -> double {
    if (!v.isNumeric())
      return 0.0;
    return v.isInteger() ? static_cast<double>(v.asNumber()) : v.asReal();
  };
  return Vec3{coord(pos->asList()[0]), coord(pos->asList()[1]),
              coord(pos->asList()[2])};
}

void injectMissingMinecartSpawnerPositions(nbt::Tag &entityTag, Vec3 spawnPos) {
  if (!entityTag.isCompound())
    return;
  if (const nbt::Tag *existing = entityTag.get("Pos");
      !existing || !existing->isList() || existing->asList().size() < 3) {
    nbt::Tag posList = nbt::Tag::makeList(6);
    posList.asList().push_back(nbt::Tag::makeDouble(spawnPos.x));
    posList.asList().push_back(nbt::Tag::makeDouble(spawnPos.y));
    posList.asList().push_back(nbt::Tag::makeDouble(spawnPos.z));
    entityTag.put("Pos", std::move(posList));
  }
  if (nbt::Tag *passengers = entityTag.get("Passengers");
      passengers && passengers->isList()) {
    for (nbt::Tag &p : passengers->asList()) {
      injectMissingMinecartSpawnerPositions(p, spawnPos);
    }
  }
}

struct MinecartCustomSpawnRules {
  int blockLightMin = 0;
  int blockLightMax = 15;
  int skyLightMin = 0;
  int skyLightMax = 15;

  bool isValidPosition(World &world, Pos pos) const {
    const int blockLight = blockLightAt(world, pos);
    const int effSkyLight =
        std::max(0, skyLightAt(world, pos) - world.skyDarken);
    return blockLight >= blockLightMin && blockLight <= blockLightMax &&
           effSkyLight >= skyLightMin && effSkyLight <= skyLightMax;
  }
};

std::optional<std::pair<int, int>>
parseMinecartLightRange(const nbt::Tag *tag) {
  if (!tag)
    return std::make_pair(0, 15);
  int minV = 0;
  int maxV = 15;
  if (tag->isInteger()) {
    minV = maxV = static_cast<int>(tag->asNumber());
  } else if (tag->isList() && tag->asList().size() == 2 &&
             tag->asList()[0].isInteger() && tag->asList()[1].isInteger()) {
    minV = static_cast<int>(tag->asList()[0].asNumber());
    maxV = static_cast<int>(tag->asList()[1].asNumber());
  } else if (tag->isCompound()) {
    const nbt::Tag *minTag = tag->get("min_inclusive");
    const nbt::Tag *maxTag = tag->get("max_inclusive");
    if (!minTag || !maxTag || !minTag->isInteger() || !maxTag->isInteger())
      return std::nullopt;
    minV = static_cast<int>(minTag->asNumber());
    maxV = static_cast<int>(maxTag->asNumber());
  } else {
    return std::nullopt;
  }
  if (minV < 0 || maxV > 15 || minV > maxV)
    return std::nullopt;
  return std::make_pair(minV, maxV);
}

std::optional<MinecartCustomSpawnRules>
parseMinecartCustomSpawnRules(const nbt::Tag &spawnData) {
  if (!spawnData.isCompound())
    return std::nullopt;
  const nbt::Tag *rulesTag = spawnData.get("custom_spawn_rules");
  if (!rulesTag || !rulesTag->isCompound())
    return std::nullopt;
  const auto blockRange =
      parseMinecartLightRange(rulesTag->get("block_light_limit"));
  const auto skyRange =
      parseMinecartLightRange(rulesTag->get("sky_light_limit"));
  if (!blockRange || !skyRange)
    return MinecartCustomSpawnRules{};
  return MinecartCustomSpawnRules{blockRange->first, blockRange->second,
                                  skyRange->first, skyRange->second};
}

std::optional<EquipmentSlot>
parseMinecartSpawnerEquipSlotName(std::string_view name) noexcept {
  if (name == "mainhand")
    return EquipmentSlot::MainHand;
  if (name == "offhand")
    return EquipmentSlot::OffHand;
  if (name == "feet")
    return EquipmentSlot::Feet;
  if (name == "legs")
    return EquipmentSlot::Legs;
  if (name == "chest")
    return EquipmentSlot::Chest;
  if (name == "head")
    return EquipmentSlot::Head;
  if (name == "body")
    return EquipmentSlot::Body;
  if (name == "saddle")
    return EquipmentSlot::Saddle;
  return std::nullopt;
}

std::optional<EquipmentSlot>
minecartSpawnerEquipSlotFromKind(EquipSlotKind kind) noexcept {
  switch (kind) {
  case EquipSlotKind::MainHand:
    return EquipmentSlot::MainHand;
  case EquipSlotKind::OffHand:
    return EquipmentSlot::OffHand;
  case EquipSlotKind::Feet:
    return EquipmentSlot::Feet;
  case EquipSlotKind::Legs:
    return EquipmentSlot::Legs;
  case EquipSlotKind::Chest:
    return EquipmentSlot::Chest;
  case EquipSlotKind::Head:
    return EquipmentSlot::Head;
  case EquipSlotKind::Body:
    return EquipmentSlot::Body;
  case EquipSlotKind::Saddle:
    return EquipmentSlot::Saddle;
  default:
    return std::nullopt;
  }
}

void applyMinecartSpawnerEquipment(World &world, Mob &mob,
                                   const nbt::Tag &spawnData) {
  // Matches SpawnData.equipment + Mob.equip + EquipmentUser.equip
  // (SpawnData.java:22, EquipmentTable.java:13-45, EquipmentUser.java:21-70).
  if (!spawnData.isCompound())
    return;
  const nbt::Tag *equipTag = spawnData.get("equipment");
  if (!equipTag || !equipTag->isCompound())
    return;
  const nbt::Tag *lootTableTag = equipTag->get("loot_table");
  if (!lootTableTag || !lootTableTag->isString() ||
      lootTableTag->asStringView().empty()) {
    return;
  }
  const LootTable *table =
      world.lootTables().find(lootTableTag->asStringView());
  if (!table)
    return;

  std::array<std::optional<float>,
             static_cast<std::size_t>(EquipmentSlot::Count)>
      dropChances{};
  if (const nbt::Tag *chancesTag = equipTag->get("slot_drop_chances")) {
    if (chancesTag->isNumeric()) {
      const float chance = static_cast<float>(
          chancesTag->isInteger() ? static_cast<double>(chancesTag->asNumber())
                                  : chancesTag->asReal());
      dropChances.fill(chance);
    } else if (chancesTag->isCompound()) {
      for (const auto &[key, val] : chancesTag->asCompound()) {
        if (!val.isNumeric())
          continue;
        const auto slotOpt = parseMinecartSpawnerEquipSlotName(key);
        if (!slotOpt)
          continue;
        const float chance = static_cast<float>(
            val.isInteger() ? static_cast<double>(val.asNumber())
                            : val.asReal());
        dropChances[static_cast<std::size_t>(*slotOpt)] = chance;
      }
    }
  }

  LootParams params;
  params.world = &world;
  params.origin = mob.position;
  params.thisEntity = &mob;
  const std::vector<ItemStack> possibleEquipment =
      table->getRandomItems(params, 0);
  std::array<bool, static_cast<std::size_t>(EquipmentSlot::Count)> inserted{};
  for (ItemStack toEquip : possibleEquipment) {
    if (toEquip.empty())
      continue;
    std::optional<EquipmentSlot> resolved;
    const EquipSlotKind eqKind =
        toEquip.item() ? toEquip.item()->equipSlot() : EquipSlotKind::None;
    if (eqKind != EquipSlotKind::None) {
      if (const auto mapped = minecartSpawnerEquipSlotFromKind(eqKind)) {
        if (!inserted[static_cast<std::size_t>(*mapped)])
          resolved = *mapped;
      }
    } else if (!inserted[static_cast<std::size_t>(EquipmentSlot::MainHand)]) {
      resolved = EquipmentSlot::MainHand;
    }
    if (!resolved)
      continue;
    const EquipmentSlot slot = *resolved;
    if (slot != EquipmentSlot::MainHand && slot != EquipmentSlot::OffHand &&
        toEquip.count > 1) {
      toEquip.count = 1;
    }
    mob.setItemSlot(slot, std::move(toEquip));
    if (const auto &chance = dropChances[static_cast<std::size_t>(slot)]) {
      mob.setDropChance(slot, *chance);
    }
    inserted[static_cast<std::size_t>(slot)] = true;
  }
}

} // namespace

MinecartSpawnerEntity::MinecartSpawnerEntity(World &world, Vec3 pos)
    : Minecart(world, pos, "minecraft:spawner_minecart") {}

void MinecartSpawnerEntity::setEntityId(std::string_view entityId) {
  if (!spawnData || !spawnData->isCompound())
    spawnData = nbt::Tag::makeCompound();
  nbt::Tag *entity = spawnData->get("entity");
  if (!entity || !entity->isCompound()) {
    spawnData->put("entity", nbt::Tag::makeCompound());
    entity = spawnData->get("entity");
  }
  if (entity)
    entity->put("id", nbt::Tag::makeString(std::string(entityId)));
}

std::string MinecartSpawnerEntity::entityId() const {
  return spawnerEntityIdOf(spawnData);
}

void MinecartSpawnerEntity::resetDelay(World &world) {
  if (maxSpawnDelay <= minSpawnDelay) {
    spawnDelay = minSpawnDelay;
  } else {
    spawnDelay = static_cast<std::int16_t>(
        minSpawnDelay + world.random.nextInt(maxSpawnDelay - minSpawnDelay));
  }
  if (spawnPotentials.has_value() && spawnPotentials->isList() &&
      !spawnPotentials->asList().empty()) {
    if (const nbt::Tag *picked =
            pickSpawnerPotential(world, *spawnPotentials)) {
      spawnData = *picked;
    }
  }
  // Matches MinecartSpawner.broadcastEvent -> broadcastEntityEvent(this, 1)
  // called from BaseSpawner.delay (MinecartSpawner.java:24-26, BaseSpawner.java:198).
  world.broadcastEntityEvent(*this, static_cast<std::uint8_t>(1));
}

void MinecartSpawnerEntity::tick(World &world) {
  Minecart::tick(world);
  if (!isRemoved())
    tickSpawner(world);
}

void MinecartSpawnerEntity::tickSpawner(World &world) {
  // Matches MinecartSpawner.java:45-48, 74-76 & BaseSpawner.java:85-187.
  const Pos blockPos = blockPosition();
  const Vec3 center{static_cast<double>(blockPos.x) + 0.5,
                    static_cast<double>(blockPos.y) + 0.5,
                    static_cast<double>(blockPos.z) + 0.5};
  const double range = static_cast<double>(requiredPlayerRange);
  bool nearPlayer = false;
  for (Entity *player : world.players()) {
    if (!player || !player->isAlive() || player->isSpectator())
      continue;
    if (player->distanceToSqr(center) <= range * range) {
      nearPlayer = true;
      break;
    }
  }
  if (!nearPlayer || !world.rules.spawnerBlocksWork)
    return;

  if (spawnDelay == -1)
    resetDelay(world);
  if (spawnDelay > 0) {
    --spawnDelay;
    return;
  }

  if (!spawnData.has_value() && spawnPotentials.has_value() &&
      spawnPotentials->isList() && !spawnPotentials->asList().empty()) {
    if (const nbt::Tag *picked =
            pickSpawnerPotential(world, *spawnPotentials)) {
      spawnData = *picked;
    }
  }

  bool didSpawn = false;
  for (int count = 0; count < spawnCount; ++count) {
    if (!spawnData)
      break;
    const std::string entId = spawnerEntityIdOf(spawnData);
    if (entId.empty()) {
      resetDelay(world);
      return;
    }
    const std::optional<Vec3> explicitPos =
        minecartSpawnerExplicitPos(*spawnData);
    const Vec3 spawnPos =
        explicitPos.has_value()
            ? *explicitPos
            : Vec3{static_cast<double>(blockPos.x) +
                       (world.random.nextDouble() - world.random.nextDouble()) *
                           static_cast<double>(spawnRange) +
                       0.5,
                   static_cast<double>(blockPos.y + world.random.nextInt(3) - 1),
                   static_cast<double>(blockPos.z) +
                       (world.random.nextDouble() - world.random.nextDouble()) *
                           static_cast<double>(spawnRange) +
                       0.5};
    const EntityType *et = entityType(entId);
    if (et != nullptr) {
      if (!world.noCollision(
              worldgen::spawnAabb(*et, spawnPos.x, spawnPos.y, spawnPos.z))) {
        continue;
      }
    } else {
      const Pos fallbackPos{static_cast<int>(std::floor(spawnPos.x)),
                            static_cast<int>(std::floor(spawnPos.y)),
                            static_cast<int>(std::floor(spawnPos.z))};
      const BlockState spawnState = world.getBlock(fallbackPos);
      if (!spawnState.isAir() &&
          !collisionShape(world, fallbackPos, spawnState).empty()) {
        continue;
      }
    }

    const Pos spawnBlockPos{static_cast<int>(std::floor(spawnPos.x)),
                            static_cast<int>(std::floor(spawnPos.y)),
                            static_cast<int>(std::floor(spawnPos.z))};
    const auto customRules = parseMinecartCustomSpawnRules(*spawnData);
    if (customRules.has_value()) {
      if (et && !mobCategorySettings(et->category).friendly &&
          world.difficulty == Difficulty::Peaceful) {
        continue;
      }
      if (!customRules->isValidPosition(world, spawnBlockPos))
        continue;
    } else if (et != nullptr) {
      if (!spawnCheckSpawnRules(*et, world, world.spawnRegistries,
                                EntitySpawnReason::Spawner, spawnBlockPos,
                                world.random)) {
        continue;
      }
    }

    std::shared_ptr<Entity> spawned;
    bool hasNoConfig = true;
    if (const nbt::Tag *rawEntity =
            extractMinecartSpawnerEntityTag(*spawnData)) {
      hasNoConfig = rawEntity->asCompound().size() == 1 &&
                    rawEntity->get("id") != nullptr &&
                    rawEntity->get("id")->isString();
      nbt::Tag entityTag = *rawEntity;
      if (!entityTag.get("id"))
        entityTag.put("id", nbt::Tag::makeString(entId));
      injectMissingMinecartSpawnerPositions(entityTag, spawnPos);
      auto decoded = entity_codec::decodeEntityNbt(world, entityTag);
      if (decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity) {
        spawned = std::move(decoded.entity);
      } else {
        // Matches BaseSpawner.java:130-137: failed entity decode resets delay
        // and returns without falling back to an unconfigured default entity.
        resetDelay(world);
        return;
      }
    }
    if (!spawned) {
      resetDelay(world);
      return;
    }

    spawned->setPos(spawnPos);
    spawned->oldPosition = spawnPos;
    spawned->yaw = world.random.nextFloat() * 360.0f;
    spawned->pitch = 0.0f;
    spawned->setYHeadRot(spawned->yaw);

    const Aabb nearbyBox{static_cast<double>(blockPos.x),
                         static_cast<double>(blockPos.y),
                         static_cast<double>(blockPos.z),
                         static_cast<double>(blockPos.x) + 1.0,
                         static_cast<double>(blockPos.y) + 1.0,
                         static_cast<double>(blockPos.z) + 1.0};
    const Aabb query = nearbyBox.inflate(static_cast<double>(spawnRange));
    int nearBy = 0;
    for (Entity *other : world.entitiesIn(query)) {
      if (!other || other == spawned.get() || other->isSpectator() ||
          other->isRemoved())
        continue;
      if (other->typeName() == spawned->typeName())
        ++nearBy;
    }
    if (nearBy >= maxNearbyEntities) {
      resetDelay(world);
      return;
    }

    if (auto *mob = dynamic_cast<Mob *>(spawned.get())) {
      if ((!customRules.has_value() &&
           !mob->checkSpawnRules(world, EntitySpawnReason::Spawner)) ||
          !mob->checkSpawnObstruction(world)) {
        continue;
      }
      if (hasNoConfig) {
        mob->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Spawner);
      }
      applyMinecartSpawnerEquipment(world, *mob, *spawnData);
    }

    if (!world.addEntity(spawned)) {
      resetDelay(world);
      return;
    }
    for (const auto &passenger : spawned->getPassengers()) {
      if (passenger)
        entity_codec::addEntityTreeToWorld(world, passenger);
    }
    world.levelEvent(2004, blockPos, 0);
    world.gameEvent(GameEventId::EntityPlace, spawnBlockPos,
                    GameEventContext::of(spawned.get()));
    didSpawn = true;
  }

  if (didSpawn)
    resetDelay(world);
}

void MinecartSpawnerEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  Minecart::addAdditionalSaveData(compound);
  entity_nbt::addTag(compound, "Delay", nbt::Tag::makeShort(spawnDelay));
  entity_nbt::addTag(compound, "MinSpawnDelay",
                     nbt::Tag::makeShort(minSpawnDelay));
  entity_nbt::addTag(compound, "MaxSpawnDelay",
                     nbt::Tag::makeShort(maxSpawnDelay));
  entity_nbt::addTag(compound, "SpawnCount", nbt::Tag::makeShort(spawnCount));
  entity_nbt::addTag(compound, "MaxNearbyEntities",
                     nbt::Tag::makeShort(maxNearbyEntities));
  entity_nbt::addTag(compound, "RequiredPlayerRange",
                     nbt::Tag::makeShort(requiredPlayerRange));
  entity_nbt::addTag(compound, "SpawnRange", nbt::Tag::makeShort(spawnRange));
  if (spawnData.has_value() && !spawnData->isEnd() &&
      !(spawnData->isCompound() && spawnData->asCompound().empty())) {
    entity_nbt::addTag(compound, "SpawnData", *spawnData);
  }
  if (spawnPotentials.has_value() && !spawnPotentials->isEnd() &&
      !(spawnPotentials->isList() && spawnPotentials->asList().empty())) {
    entity_nbt::addTag(compound, "SpawnPotentials", *spawnPotentials);
  }
}

void MinecartSpawnerEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  Minecart::readAdditionalSaveData(compound);
  using namespace entity_nbt;
  auto readShort = [&compound](std::string_view key, std::int16_t fallback) {
    if (auto v = integerField(compound, key))
      return static_cast<std::int16_t>(*v);
    return fallback;
  };
  spawnDelay = readShort("Delay", kDefaultSpawnDelay);
  spawnData.reset();
  if (const nbt::Tag *data = field(compound, "SpawnData");
      data && !data->isEnd())
    spawnData = *data;
  spawnPotentials.reset();
  if (const nbt::Tag *potentials = field(compound, "SpawnPotentials");
      potentials && potentials->isList() && !potentials->asList().empty()) {
    spawnPotentials = *potentials;
  }
  minSpawnDelay = readShort("MinSpawnDelay", kDefaultMinSpawnDelay);
  maxSpawnDelay = readShort("MaxSpawnDelay", kDefaultMaxSpawnDelay);
  spawnCount = readShort("SpawnCount", kDefaultSpawnCount);
  maxNearbyEntities = readShort("MaxNearbyEntities", kDefaultMaxNearbyEntities);
  requiredPlayerRange =
      readShort("RequiredPlayerRange", kDefaultRequiredPlayerRange);
  spawnRange = readShort("SpawnRange", kDefaultSpawnRange);
}

bool MinecartSpawnerEntity::readAdditionalSaveDataChecked(
    World &world, const nbt::Tag &compound, bool &unsupported,
    std::string &error) {
  if (!Minecart::readAdditionalSaveDataChecked(world, compound, unsupported,
                                               error))
    return false;
  readAdditionalSaveData(compound);
  return true;
}
} // namespace tuff
