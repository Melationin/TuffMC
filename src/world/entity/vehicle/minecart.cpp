#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/loot/loot_context.hpp"
#include "tuff/world/loot/loot_table.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"

#include <algorithm>
#include <memory>
#include <utility>

namespace tuff {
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
Vec3 Minecart::getPassengerAttachmentPoint(const Entity &,
                                           EntityDimensions dims,
                                           float scale) const {
  const bool flippedBox = false;
  (void)flippedBox;
  const double offset = static_cast<double>(dims.height) * 0.75 - 0.5;
  return {0.0, offset * static_cast<double>(scale), 0.0};
}
bool Minecart::ignoreExplosion(World &) const { return false; }
void Minecart::push(Entity &entity) {
  double xa = entity.position.x - position.x;
  double za = entity.position.z - position.z;
  double dd = xa * xa + za * za;
  if (dd >= 1.0e-4f) {
    dd = std::sqrt(dd);
    xa /= dd;
    za /= dd;
    double pow = 1.0 / dd;
    if (pow > 1)
      pow = 1;
    xa *= pow * 0.1f * 0.5;
    za *= pow * 0.1f * 0.5;
    if (auto *other = dynamic_cast<Minecart *>(&entity)) {
      double xo = other->position.x - position.x;
      double zo = other->position.z - position.z;
      Vec3 dir{xo, 0, zo};
      dir = dir.normalize();
      Vec3 facing{std::cos(yaw * std::numbers::pi / 180.0), 0,
                  std::sin(yaw * std::numbers::pi / 180.0)};
      facing = facing.normalize();
      double dotValue =
          std::abs(dir.x * facing.x + dir.z * facing.z);
      if (dotValue >= 0.8) {
        flushPendingSectionPush();
        other->flushPendingSectionPush();
        Vec3 movement = deltaMovement;
        Vec3 entityMovement = other->deltaMovement;
        double xdd = (entityMovement.x + movement.x) / 2.0;
        double zdd = (entityMovement.z + movement.z) / 2.0;
        deltaMovement = movement.multiply(0.2, 1.0, 0.2);
        push(xdd - xa, 0, zdd - za);
        other->deltaMovement = entityMovement.multiply(0.2, 1.0, 0.2);
        other->push(xdd + xa, 0, zdd + za);
      }
    } else {
      push(-xa, 0, -za);
      entity.push(xa / 4.0, 0, za / 4.0);
    }
  }
}
Pos Minecart::currentBlockPosOrRailBelow(World &world) const {
  int xt = static_cast<int>(std::floor(position.x));
  int yt = static_cast<int>(std::floor(position.y));
  int zt = static_cast<int>(std::floor(position.z));
  if (isRailBlock(world.getBlock({xt, yt - 1, zt})))
    --yt;
  return {xt, yt, zt};
}
double Minecart::maxSpeed(World &world) const {
  return isInWater(world) ? 0.2 : 0.4;
}
Vec3 Minecart::naturalSlowdown(World &world, Vec3 movement) const {
  double factor = 0.96;
  Vec3 result = movement.multiply(factor, 0.0, factor);
  if (isInWater(world))
    result = result * 0.95;
  return result;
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

void Minecart::makeStepAlongTrack(World &, Pos, RailShape, double &left) {
  left = 0.0;
}

void Minecart::tickNewBehavior(World &world) {
  deltaMovement.y -= isInWater(world) ? 0.005 : 0.04;
  constexpr double kExperimentalMaxSpeed = 1.0;
  int stepsLeft = 8;
  double movementLeft = deltaMovement.horizontalDistance();
  do {
    const Pos railPosBlock = currentBlockPosOrRailBelow(world);
    const BlockState state = world.getBlock(railPosBlock);
    onRails = isRailBlock(state);
    if (!onRails) {
      comeOffTrack(world);
      break;
    }
    fallDistance = 0.0;
    if (state.is(Blocks::ACTIVATOR_RAIL))
      activateMinecart(world, railPosBlock, poweredOf(state));
    const RailShape shape = railShapeOf(state);
    Vec3 vel = {deltaMovement.x, 0.0, deltaMovement.z};
    if (state.is(Blocks::POWERED_RAIL)) {
      if (poweredOf(state)) {
        const double h = vel.horizontalDistance();
        if (h > 0.01)
          vel += Vec3{vel.x / h * 0.06, 0.0, vel.z / h * 0.06};
        else {
          if (shape == RailShape::EastWest) {
            if (isRedstoneConductor(
                    world.getBlock(railPosBlock.relative(Direction::West))))
              vel.x = 0.02;
            else if (isRedstoneConductor(
                         world.getBlock(railPosBlock.relative(Direction::East))))
              vel.x = -0.02;
          } else if (shape == RailShape::NorthSouth) {
            if (isRedstoneConductor(
                    world.getBlock(railPosBlock.relative(Direction::North))))
              vel.z = 0.02;
            else if (isRedstoneConductor(world.getBlock(
                         railPosBlock.relative(Direction::South))))
              vel.z = -0.02;
          }
        }
      } else {
        const double h = vel.horizontalDistance();
        vel = h < 0.03 ? Vec3{} : vel * 0.5;
      }
    }
    vel = naturalSlowdown(world, vel);
    const double speed = vel.horizontalDistance();
    if (speed > kExperimentalMaxSpeed)
      vel = vel * (kExperimentalMaxSpeed / speed);
    deltaMovement = {vel.x, deltaMovement.y, vel.z};

    const double stepDist = std::min(vel.horizontalDistance(), 0.5);
    if (stepDist > 1.0e-7) {
      const Vec3 unit{vel.x / std::max(1.0e-9, vel.horizontalDistance()), 0.0,
                      vel.z / std::max(1.0e-9, vel.horizontalDistance())};
      move(world, MoverType::Self, unit * stepDist);
      movementLeft -= stepDist;
      const Pos curRail = currentBlockPosOrRailBelow(world);
      if (auto snapped = railPos(world, position.x, curRail.y, position.z))
        setPos(position.x, snapped->y, position.z);
      double tmpLeft = movementLeft;
      makeStepAlongTrack(world, curRail, shape, tmpLeft);
    } else {
      break;
    }
  } while (movementLeft > 1.0e-5 && --stepsLeft > 0 && isAlive());
  applyEffectsFromBlocks(world);
  pushAndPickupEntities(world);
}
void Minecart::tickOldBehavior(World &world) {
  deltaMovement.y -= isInWater(world) ? 0.005 : 0.04;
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
  move(world, deltaMovement);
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
  double scale = 1.0;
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
  if (powered && hurtTime == 0) {
    hurtDir = -hurtDir;
    hurtTime = 10;
    damage = 50.0f;
  }
}
void Minecart::pushAndPickupEntities(World &world) {
  Aabb hitbox = boundingBox().inflate(0.2f, 0.0, 0.2f);
  if (deltaMovement.horizontalDistanceSqr() >= 0.01) {
    const std::uint8_t mask =
        static_cast<std::uint8_t>(EntitySectionFlag::Pushable) |
        static_cast<std::uint8_t>(EntitySectionFlag::Minecart);
    world.forEachEntityInFlags(hitbox, mask, [&](Entity &entity) {
      if (&entity != this && (entity.isMinecart() || entity.isPushable()))
        entity.push(*this);
    });
  } else {
    world.forEachEntityInFlags(
        hitbox, static_cast<std::uint8_t>(EntitySectionFlag::Pushable),
        [&](Entity &entity) {
          if (&entity != this && entity.isPushable())
            entity.push(*this);
        });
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

Vec3 AbstractMinecartContainer::naturalSlowdown(World &world,
                                                Vec3 movement) const {
  int freeSlots = 0;
  for (const auto &s : items_)
    if (s.empty())
      ++freeSlots;
  const int size = std::max(1, static_cast<int>(items_.size()));
  const double fillRatio = 1.0 - static_cast<double>(freeSlots) / size;
  const double factor = 0.98 + (1.0 - fillRatio) * 0.01;
  Vec3 result = movement.multiply(factor, 0.0, factor);
  if (isInWater(world))
    result = result * 0.95;
  return result;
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

void MinecartHopper::makeStepAlongTrack(World &world, Pos, RailShape,
                                        double &) {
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
  if (auto container = world.containerEntity(abovePos)) {
    for (int i = 0; i < container->containerSize(); ++i) {
      const ItemStack &s = container->getItem(i);
      if (s.empty())
        continue;
      ItemStack single = container->removeItem(i, 1);
      ItemStack rem = addItemToContainer(world, single);
      if (rem.empty()) {
        container->setChanged(world);
        return true;
      }
      container->setItem(i, s);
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

void MinecartTNT::primeFuse() {
  fuse = 80;
}

void MinecartTNT::primeFuse(World &world) {
  if (!world.rules.tntExplodes)
    return;
  fuse = 80;
  world.broadcastEntityEvent(*this, EntityEvent::EatGrass);
  if (!isSilent()) {
    world.playSound("minecraft:entity.tnt.primed", SoundSource::Blocks, position,
                    1.0f, 1.0f);
  }
}

void MinecartTNT::activateMinecart(World &world, Pos, bool powered) {
  if (powered && fuse < 0)
    primeFuse(world);
}

void MinecartTNT::explode(World &world, double speedSqr) {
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
  // 源码对照 `MinecartTNT.java:171-189`：仅当已点燃（`isPrimed()` 即 `fuse > -1`）时保护铁轨及其下方支撑方块；
  // 未点燃的高速碰撞/摔落瞬爆不会置 `fuse = 0`，因此会正常炸毁铁轨。
  discard();
  world.explode(this, position, power, false, nullptr,
                ExplosionInteraction::Tnt);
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

bool MinecartTNT::hurt(World &world, DamageKind kind, float amount) {
  if (kind == DamageKind::Fire || kind == DamageKind::Lava) {
    if (fuse < 0)
      fuse = world.random.nextInt(20) + world.random.nextInt(20);
  } else if (kind == DamageKind::Explosion) {
    explode(world, deltaMovement.horizontalDistanceSqr());
    return true;
  }
  return Minecart::hurt(world, kind, amount);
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

Vec3 MinecartFurnace::naturalSlowdown(World &world, Vec3 movement) const {
  Vec3 next;
  if (pushForce.lengthSqr() > 1.0e-7) {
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
}

void MinecartSpawnerEntity::tick(World &world) {
  Minecart::tick(world);
  if (!isRemoved())
    tickSpawner(world);
}

void MinecartSpawnerEntity::tickSpawner(World &world) {
  const Vec3 center = position;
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
  const Pos blockPos{static_cast<int>(std::floor(position.x)),
                     static_cast<int>(std::floor(position.y)),
                     static_cast<int>(std::floor(position.z))};
  for (int count = 0; count < spawnCount; ++count) {
    if (!spawnData)
      break;
    const std::string entId = spawnerEntityIdOf(spawnData);
    if (entId.empty()) {
      resetDelay(world);
      return;
    }
    const double dx =
        (world.random.nextDouble() - world.random.nextDouble()) *
            static_cast<double>(spawnRange) +
        0.5;
    const double dy = static_cast<double>(world.random.nextInt(3) - 1);
    const double dz =
        (world.random.nextDouble() - world.random.nextDouble()) *
            static_cast<double>(spawnRange) +
        0.5;
    const Vec3 spawnPos{std::floor(position.x) + dx,
                        std::floor(position.y) + dy,
                        std::floor(position.z) + dz};
    const EntityType *et = entityType(entId);
    if (et != nullptr) {
      const Aabb testBox{spawnPos.x - et->width * 0.5, spawnPos.y,
                         spawnPos.z - et->width * 0.5,
                         spawnPos.x + et->width * 0.5,
                         spawnPos.y + et->height,
                         spawnPos.z + et->width * 0.5};
      if (!world.noCollision(testBox))
        continue;
    }

    std::shared_ptr<Entity> spawned;
    bool hasNoConfig = true;
    if (const nbt::Tag *rawEntity =
            spawnData->isCompound() ? spawnData->get("entity") : nullptr;
        rawEntity && rawEntity->isCompound()) {
      hasNoConfig = rawEntity->asCompound().size() == 1 &&
                    rawEntity->get("id") != nullptr &&
                    rawEntity->get("id")->isString();
      nbt::Tag entityTag = *rawEntity;
      if (!entityTag.get("id"))
        entityTag.put("id", nbt::Tag::makeString(entId));
      nbt::Tag posList = nbt::Tag::makeList(6);
      posList.asList().push_back(nbt::Tag::makeDouble(spawnPos.x));
      posList.asList().push_back(nbt::Tag::makeDouble(spawnPos.y));
      posList.asList().push_back(nbt::Tag::makeDouble(spawnPos.z));
      entityTag.put("Pos", std::move(posList));
      auto decoded = entity_codec::decodeEntityNbt(world, entityTag);
      if (decoded.status == entity_codec::DecodeStatus::Ok && decoded.entity)
        spawned = std::move(decoded.entity);
    }
    if (!spawned)
      spawned = createEntityById(world, entId, spawnPos);
    if (!spawned)
      continue;

    spawned->setPos(spawnPos);
    spawned->oldPosition = spawnPos;
    spawned->yaw = world.random.nextFloat() * 360.0f;
    spawned->pitch = 0.0f;
    spawned->setYHeadRot(spawned->yaw);

    const Aabb nearbyBox{std::floor(position.x), std::floor(position.y),
                         std::floor(position.z), std::floor(position.x) + 1.0,
                         std::floor(position.y) + 1.0,
                         std::floor(position.z) + 1.0};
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
      if (!mob->checkSpawnObstruction(world))
        continue;
      if (hasNoConfig) {
        mob->finalizeSpawn(world, SpawnGroupData{}, EntitySpawnReason::Spawner);
      }
    }

    if (!world.addEntity(spawned)) {
      resetDelay(world);
      return;
    }
    world.levelEvent(2004, blockPos, 0);
    world.gameEvent(GameEventId::EntityPlace,
                    Pos{static_cast<int>(std::floor(spawnPos.x)),
                        static_cast<int>(std::floor(spawnPos.y)),
                        static_cast<int>(std::floor(spawnPos.z))},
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
