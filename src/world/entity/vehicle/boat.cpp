#include "world/entity/internal.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace tuff {

int ContainerEntity::comparatorSignal() const {
  const int size = containerSize();
  if (size <= 0)
    return 0;
  float total = 0.0f;
  bool any = false;
  for (int i = 0; i < size; ++i) {
    const ItemStack &s = getContainerItem(i);
    if (!s.empty()) {
      any = true;
      total += static_cast<float>(s.count) /
               static_cast<float>(std::max(1, s.maxStackSize()));
    }
  }
  const float avg = total / static_cast<float>(size);
  return static_cast<int>(std::floor(avg * 14.0f)) + (any ? 1 : 0);
}

bool ContainerEntity::isContainerEmpty() const {
  for (int i = 0; i < containerSize(); ++i)
    if (!getContainerItem(i).empty())
      return false;
  return true;
}

bool ContainerEntity::isContainerFull() const {
  for (int i = 0; i < containerSize(); ++i) {
    const ItemStack &s = getContainerItem(i);
    if (s.empty() || s.count < s.maxStackSize())
      return false;
  }
  return true;
}

ItemStack ContainerEntity::addItemToContainer(World &world, ItemStack stack) {
  if (stack.empty())
    return stack;
  const int size = containerSize();
  const int maxStack = std::max(1, stack.maxStackSize());
  for (int i = 0; i < size && stack.count > 0; ++i) {
    const ItemStack &cur = getContainerItem(i);
    if (!cur.empty() && cur.isSameItemSameComponents(stack)) {
      const int slotLimit = std::max(1, std::min(maxStack, cur.maxStackSize()));
      if (cur.count < slotLimit) {
        const int move = std::min(stack.count, slotLimit - cur.count);
        ItemStack updated = cur;
        updated.count += move;
        setContainerItem(i, std::move(updated));
        stack.count -= move;
      }
    }
  }
  for (int i = 0; i < size && stack.count > 0; ++i) {
    if (getContainerItem(i).empty()) {
      const int move = std::min(stack.count, maxStack);
      ItemStack placed = stack;
      placed.count = move;
      setContainerItem(i, std::move(placed));
      stack.count -= move;
    }
  }
  setContainerChanged(world);
  return stack;
}

VehicleEntity::VehicleEntity(std::string typeName) : Entity(std::move(typeName)) {
  entityData_.define(kDataHurtId, EntityDataSerializer::Int, hurtTime);
  entityData_.define(kDataHurtDirId, EntityDataSerializer::Int, hurtDir);
  entityData_.define(kDataDamageId, EntityDataSerializer::Float, damage);
}

void VehicleEntity::syncDataFields() {
  entityData_.set(kDataHurtId, hurtTime);
  entityData_.set(kDataHurtDirId, hurtDir);
  entityData_.set(kDataDamageId, damage);
}

void VehicleEntity::tickHurtDecay() {
  if (hurtTime > 0)
    --hurtTime;
  if (damage > 0.0f)
    damage = std::max(0.0f, damage - 1.0f);
}

void VehicleEntity::onDestroyDrop(World &world) {
  if (!world.rules.entityDrops)
    return;
  const std::string item = dropItemId();
  if (!item.empty())
    spawnAtLocation(world, itemStack(item, 1));
}

bool VehicleEntity::hurt(World &world, DamageKind, float amount) {
  if (isRemoved())
    return true;
  hurtDir = -hurtDir;
  hurtTime = 10;
  damage += amount * 10.0f;
  if (damage > 40.0f) {
    ejectPassengers();
    onDestroyDrop(world);
    discard();
  }
  return true;
}

AbstractBoat::AbstractBoat(World &world, Vec3 pos, std::string typeName,
                           std::string dropItem)
    : VehicleEntity(std::move(typeName)), dropItemId_(std::move(dropItem)) {
  (void)world;
  blocksBuilding = true;
  entityData_.define(kDataPaddleLeftId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataPaddleRightId, EntityDataSerializer::Boolean, false);
  entityData_.define(kDataBubbleTimeId, EntityDataSerializer::Int, 0);
  setPos(pos);
  oldPosition = pos;
}

void AbstractBoat::syncDataFields() {
  VehicleEntity::syncDataFields();
  entityData_.set(kDataPaddleLeftId, paddleLeft);
  entityData_.set(kDataPaddleRightId, paddleRight);
  entityData_.set(kDataBubbleTimeId, bubbleTime);
}

void AbstractBoat::setPaddleState(bool left, bool right) {
  paddleLeft = left;
  paddleRight = right;
  syncDataFields();
}

std::shared_ptr<Entity> AbstractBoat::getControllingPassenger() const {
  if (!passengers_.empty()) {
    if (auto first = passengers_.front().lock();
        first && !first->isRemoved() && first->isLiving()) {
      return first;
    }
  }
  return nullptr;
}

Vec3 AbstractBoat::getPassengerAttachmentPoint(const Entity &passenger,
                                               EntityDimensions,
                                               float scale) const {
  (void)scale;
  float offset = 0.0f;
  if (passengers_.size() > 1) {
    int idx = 0;
    for (std::size_t i = 0; i < passengers_.size(); ++i) {
      if (passengers_[i].lock().get() == &passenger) {
        idx = static_cast<int>(i);
        break;
      }
    }
    offset = (idx == 0) ? 0.2f : -0.6f;
  }
  const double rad = static_cast<double>(yaw) * std::numbers::pi / 180.0;
  return {-std::sin(rad) * offset, rideHeightOffset(), std::cos(rad) * offset};
}

void AbstractBoat::push(Entity &entity) {
  if (dynamic_cast<const AbstractBoat *>(&entity) != nullptr) {
    if (entity.boundingBox().minY < boundingBox().maxY)
      VehicleEntity::push(entity);
  } else if (entity.boundingBox().minY <= boundingBox().minY) {
    VehicleEntity::push(entity);
  }
}

void AbstractBoat::checkFallDamage(World &world, double ya, bool onGroundNow) {
  lastYd_ = deltaMovement.y;
  if (!isPassenger()) {
    if (onGroundNow) {
      resetFallDistance();
    } else {
      const Pos below = blockPosition().relative(Direction::Down);
      const FluidState fs = resolveEntityFluidState(world.getBlock(below));
      if (!entity_internal::isWaterFluidState(fs) && ya < 0.0)
        fallDistance -= static_cast<double>(static_cast<float>(ya));
    }
  }
}

void AbstractBoat::onAboveBubbleColumn(World &world, bool dragDown, Pos) {
  isAboveBubbleColumn_ = true;
  bubbleColumnDirectionIsDown_ = dragDown;
  if (bubbleTime == 0) {
    bubbleTime = 60;
    syncDataFields();
  }
  const bool underWater = status_ == Status::UnderWater ||
                          status_ == Status::UnderFlowingWater;
  if (!underWater && getRandom().nextInt(100) == 0) {
    auto ctrl = getControllingPassenger();
    world.gameEvent(GameEventId::Splash, position,
                    GameEventContext::of(ctrl.get()));
  }
}

void AbstractBoat::onInsideBubbleColumn(World &world, bool dragDown) {
  Entity::onInsideBubbleColumn(world, dragDown);
}

void AbstractBoat::tickBubbleColumn() {
  if (!isAboveBubbleColumn_) {
    if (bubbleTime != 0) {
      bubbleTime = 0;
      syncDataFields();
    }
  }
  if (bubbleTime > 0) {
    --bubbleTime;
    syncDataFields();
    const int diff = 60 - bubbleTime - 1;
    if (diff > 0 && bubbleTime == 0) {
      bubbleTime = 0;
      syncDataFields();
      if (bubbleColumnDirectionIsDown_) {
        deltaMovement.y -= 0.7;
        ejectPassengers();
      } else {
        bool hasPlayer = false;
        for (const auto &p : getPassengers()) {
          if (p && p->isPlayer()) {
            hasPlayer = true;
            break;
          }
        }
        deltaMovement.y = hasPlayer ? 2.7 : 0.6;
      }
    }
    isAboveBubbleColumn_ = false;
  }
}

std::optional<AbstractBoat::Status>
AbstractBoat::isUnderwater(World &world) const {
  const Aabb box = boundingBox();
  const double maxY = box.maxY + 0.001;
  const int x0 = static_cast<int>(std::floor(box.minX));
  const int x1 = static_cast<int>(std::ceil(box.maxX));
  const int y0 = static_cast<int>(std::floor(box.maxY));
  const int y1 = static_cast<int>(std::ceil(maxY));
  const int z0 = static_cast<int>(std::floor(box.minZ));
  const int z1 = static_cast<int>(std::ceil(box.maxZ));

  bool under = false;
  for (int x = x0; x < x1; ++x)
    for (int y = y0; y < y1; ++y)
      for (int z = z0; z < z1; ++z) {
        const Pos p{x, y, z};
        const FluidState fs = resolveEntityFluidState(world.getBlock(p));
        if (entity_internal::isWaterFluidState(fs) &&
            maxY < static_cast<double>(y) +
                       static_cast<double>(tuff::fluidHeight(world, p, fs))) {
          if (!fs.isSource())
            return Status::UnderFlowingWater;
          under = true;
        }
      }
  return under ? std::optional<Status>(Status::UnderWater) : std::nullopt;
}

bool AbstractBoat::checkInWater(World &world) {
  const Aabb bb = boundingBox();
  const int minX = static_cast<int>(std::floor(bb.minX));
  const int maxX = static_cast<int>(std::ceil(bb.maxX));
  const int minY = static_cast<int>(std::floor(bb.minY));
  const int maxY = static_cast<int>(std::ceil(bb.minY + 0.001));
  const int minZ = static_cast<int>(std::floor(bb.minZ));
  const int maxZ = static_cast<int>(std::ceil(bb.maxZ));
  bool inWater = false;
  waterLevel_ = -std::numeric_limits<double>::max();
  for (int x = minX; x < maxX; ++x)
    for (int y = minY; y < maxY; ++y)
      for (int z = minZ; z < maxZ; ++z) {
        const Pos p{x, y, z};
        const FluidState fs = resolveEntityFluidState(world.getBlock(p));
        if (entity_internal::isWaterFluidState(fs)) {
          const float height =
              static_cast<float>(y) + tuff::fluidHeight(world, p, fs);
          waterLevel_ = std::max(static_cast<double>(height), waterLevel_);
          inWater |= (bb.minY < static_cast<double>(height));
        }
      }
  return inWater;
}

AbstractBoat::Status AbstractBoat::computeStatus(World &world) {
  if (auto waterStatus = isUnderwater(world)) {
    waterLevel_ = boundingBox().maxY;
    return *waterStatus;
  }
  if (checkInWater(world))
    return Status::InWater;
  const float friction = getGroundFriction(world);
  if (friction > 0.0f) {
    landFriction_ = friction;
    return Status::OnLand;
  }
  return Status::InAir;
}

double AbstractBoat::getWaterLevelAbove(World &world) const {
  const Aabb aabb = boundingBox();
  const int minX = static_cast<int>(std::floor(aabb.minX));
  const int maxX = static_cast<int>(std::ceil(aabb.maxX));
  const int minY = static_cast<int>(std::floor(aabb.maxY));
  const int maxY = static_cast<int>(std::ceil(aabb.maxY - lastYd_));
  const int minZ = static_cast<int>(std::floor(aabb.minZ));
  const int maxZ = static_cast<int>(std::ceil(aabb.maxZ));
  for (int y = minY; y < maxY; ++y) {
    float blockHeight = 0.0f;
    bool fullWater = false;
    for (int x = minX; x < maxX && !fullWater; ++x) {
      for (int z = minZ; z < maxZ; ++z) {
        const Pos p{x, y, z};
        const FluidState fs = resolveEntityFluidState(world.getBlock(p));
        if (entity_internal::isWaterFluidState(fs)) {
          blockHeight = std::max(blockHeight, tuff::fluidHeight(world, p, fs));
        }
        if (blockHeight >= 1.0f) {
          fullWater = true;
          break;
        }
      }
    }
    if (blockHeight < 1.0f)
      return static_cast<double>(y) + static_cast<double>(blockHeight);
  }
  return static_cast<double>(maxY + 1);
}

float AbstractBoat::getGroundFriction(World &world) const {
  const Aabb bb = boundingBox();
  const Aabb box{bb.minX, bb.minY - 0.001, bb.minZ, bb.maxX, bb.minY, bb.maxZ};
  const int x0 = static_cast<int>(std::floor(box.minX)) - 1;
  const int x1 = static_cast<int>(std::ceil(box.maxX)) + 1;
  const int y0 = static_cast<int>(std::floor(box.minY)) - 1;
  const int y1 = static_cast<int>(std::ceil(box.maxY)) + 1;
  const int z0 = static_cast<int>(std::floor(box.minZ)) - 1;
  const int z1 = static_cast<int>(std::ceil(box.maxZ)) + 1;
  float friction = 0.0f;
  int count = 0;
  VoxelShape scratch;
  for (int x = x0; x < x1; ++x) {
    for (int z = z0; z < z1; ++z) {
      const int edges = ((x != x0 && x != x1 - 1) ? 0 : 1) +
                        ((z != z0 && z != z1 - 1) ? 0 : 1);
      if (edges == 2)
        continue;
      for (int y = y0; y < y1; ++y) {
        if (edges > 0 && (y == y0 || y == y1 - 1))
          continue;
        const Pos blockPos{x, y, z};
        const BlockState s = world.getBlock(blockPos);
        if (s.isAir() || s.name() == "minecraft:lily_pad")
          continue;
        const VoxelShape &shape =
            entity_internal::shapeAt(world, blockPos, s, scratch);
        if (shape.empty())
          continue;
        bool intersects = false;
        for (const ShapeBox &part : shape) {
          const Aabb partBox{x + part.x0 / 16.0, y + part.y0 / 16.0,
                             z + part.z0 / 16.0, x + part.x1 / 16.0,
                             y + part.y1 / 16.0, z + part.z1 / 16.0};
          if (partBox.maxX > box.minX + 1.0e-7 &&
              partBox.minX < box.maxX - 1.0e-7 &&
              partBox.maxY > box.minY + 1.0e-7 &&
              partBox.minY < box.maxY - 1.0e-7 &&
              partBox.maxZ > box.minZ + 1.0e-7 &&
              partBox.minZ < box.maxZ - 1.0e-7) {
            intersects = true;
            break;
          }
        }
        if (intersects) {
          friction += s.block().metadata().friction;
          ++count;
        }
      }
    }
  }
  return count > 0 ? (friction / static_cast<float>(count)) : 0.0f;
}

void AbstractBoat::floatBoat(World &world) {
  constexpr double kGravity = 0.04;
  double vspeed = isNoGravity() ? 0.0 : -kGravity;
  double buoyancy = 0.0;
  float invFriction = 0.05f;
  if (oldStatus_ == Status::InAir && status_ != Status::InAir &&
      status_ != Status::OnLand) {
    waterLevel_ = position.y + static_cast<double>(dimensions().height);
    const double targetY =
        getWaterLevelAbove(world) - static_cast<double>(dimensions().height) +
        0.101;
    if (world.noCollision(
            this, boundingBox().move(0.0, targetY - position.y, 0.0))) {
      setPos(position.x, targetY, position.z);
      deltaMovement.y = 0.0;
      lastYd_ = 0.0;
    }
    status_ = Status::InWater;
  } else {
    if (status_ == Status::InWater) {
      buoyancy =
          (waterLevel_ - position.y) / static_cast<double>(dimensions().height);
      invFriction = 0.9f;
    } else if (status_ == Status::UnderFlowingWater) {
      vspeed = -7.0e-4;
      invFriction = 0.9f;
    } else if (status_ == Status::UnderWater) {
      buoyancy = static_cast<double>(0.01f);
      invFriction = 0.45f;
    } else if (status_ == Status::InAir) {
      invFriction = 0.9f;
    } else if (status_ == Status::OnLand) {
      invFriction = landFriction_;
      if (auto ctrl = getControllingPassenger(); ctrl && ctrl->isPlayer())
        landFriction_ /= 2.0f;
    }
    deltaMovement = {deltaMovement.x * static_cast<double>(invFriction),
                     deltaMovement.y + vspeed,
                     deltaMovement.z * static_cast<double>(invFriction)};
    deltaRotation_ *= invFriction;
    if (buoyancy > 0.0) {
      deltaMovement.y =
          (deltaMovement.y + buoyancy * (kGravity / 0.65)) * 0.75;
    }
  }
}

void AbstractBoat::controlBoat() {
  if (passengers_.empty())
    return;
  float acceleration = 0.0f;
  if (inputLeft)
    deltaRotation_ -= 1.0f;
  if (inputRight)
    deltaRotation_ += 1.0f;
  if (inputRight != inputLeft && !inputUp && !inputDown)
    acceleration += 0.005f;
  yaw += deltaRotation_;
  if (inputUp)
    acceleration += 0.04f;
  if (inputDown)
    acceleration -= 0.005f;
  const double rad = static_cast<double>(yaw) * std::numbers::pi / 180.0;
  deltaMovement.x += std::sin(-rad) * acceleration;
  deltaMovement.z += std::cos(rad) * acceleration;
  setPaddleState((inputRight && !inputLeft) || inputUp,
                 (inputLeft && !inputRight) || inputUp);
}

void AbstractBoat::tick(World &world) {
  oldStatus_ = status_;
  status_ = computeStatus(world);
  if (status_ != Status::UnderWater && status_ != Status::UnderFlowingWater)
    outOfControlTicks_ = 0.0f;
  else
    outOfControlTicks_ += 1.0f;
  if (outOfControlTicks_ >= 60.0f)
    ejectPassengers();
  tickHurtDecay();
  baseTick(world);
  const auto firstPassenger = getFirstPassenger();
  if (!firstPassenger || !firstPassenger->isPlayer()) {
    setPaddleState(false, false);
  }
  floatBoat(world);
  if (inputLeft || inputRight || inputUp || inputDown) {
    controlBoat();
  }
  move(world, MoverType::Self, deltaMovement);
  applyEffectsFromBlocks(world);
  tickBubbleColumn();

  const Aabb check = boundingBox().inflate(0.2f, -0.01f, 0.2f);
  std::vector<Entity *> nearby;
  world.forEachEntityInFlags(
      check, static_cast<std::uint8_t>(EntitySectionFlag::Pushable),
      [&](Entity &other) {
        if (&other != this && !other.isRemoved() && !other.isSpectator() &&
            other.isPushable()) {
          nearby.push_back(&other);
        }
      });
  if (!nearby.empty()) {
    const auto ctrl = getControllingPassenger();
    const bool addNewPassengers = !(ctrl && ctrl->isPlayer());
    for (Entity *entity : nearby) {
      if (!entity || entity->isRemoved() || entity->hasPassenger(*this))
        continue;
      if (addNewPassengers &&
          static_cast<int>(passengers_.size()) < maxPassengers() &&
          !entity->isPassenger() && hasEnoughSpaceFor(*entity) &&
          entity->isLiving() && !entity->isPlayer() &&
          !world.hasTag(entity->typeName(),
                        EntityTypeTag::CannotBePushedOntoBoats)) {
        entity->startRiding(*this);
      } else {
        push(*entity);
      }
    }
  }
}

Boat::Boat(World &world, Vec3 pos, std::string typeName, std::string dropItem)
    : AbstractBoat(world, pos, std::move(typeName), std::move(dropItem)) {}

ChestBoat::ChestBoat(World &world, Vec3 pos, std::string typeName,
                     std::string dropItem)
    : AbstractBoat(world, pos, std::move(typeName), std::move(dropItem)),
      items_(27) {}

Raft::Raft(World &world, Vec3 pos, std::string typeName, std::string dropItem)
    : Boat(world, pos, std::move(typeName), std::move(dropItem)) {}

ChestRaft::ChestRaft(World &world, Vec3 pos, std::string typeName,
                     std::string dropItem)
    : ChestBoat(world, pos, std::move(typeName), std::move(dropItem)) {}

const ItemStack &ChestBoat::getContainerItem(int slot) const {
  static const ItemStack kEmpty;
  if (slot < 0 || slot >= 27)
    return kEmpty;
  return items_[static_cast<std::size_t>(slot)];
}

void ChestBoat::setContainerItem(int slot, ItemStack stack) {
  if (slot >= 0 && slot < 27)
    items_[static_cast<std::size_t>(slot)] = std::move(stack);
}

ItemStack ChestBoat::removeContainerItem(int slot, int count) {
  if (slot < 0 || slot >= 27 || count <= 0)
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

void ChestBoat::setContainerChanged(World &) {}

void ChestBoat::onDestroyDrop(World &world) {
  AbstractBoat::onDestroyDrop(world);
  if (!world.rules.entityDrops)
    return;
  for (const auto &s : items_)
    if (!s.empty())
      spawnAtLocation(world, s);
}

bool AbstractBoat::interact(World &, ServerPlayer &player) {
  return player.startRiding(*this);
}

void ChestBoat::addAdditionalSaveData(nbt::Tag &compound) const {
  AbstractBoat::addAdditionalSaveData(compound);
  entity_nbt::encodeContainerItems(compound, *this);
}

void ChestBoat::readAdditionalSaveData(const nbt::Tag &compound) {
  AbstractBoat::readAdditionalSaveData(compound);
  std::string ignored;
  entity_nbt::decodeContainerItems(compound, *this, nullptr, ignored);
}

bool ChestBoat::readAdditionalSaveDataChecked(World &world,
                                              const nbt::Tag &compound,
                                              bool &unsupported,
                                              std::string &error) {
  AbstractBoat::readAdditionalSaveData(compound);
  if (!entity_nbt::decodeContainerItems(compound, *this, &world, error)) {
    unsupported = false;
    return false;
  }
  return true;
}

} // namespace tuff
