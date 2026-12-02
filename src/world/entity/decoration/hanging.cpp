#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/block/redstone.hpp"

#include <algorithm>
#include <cmath>

namespace tuff {
namespace {

Vec3 dirStepVec(Direction direction) {
  switch (direction) {
  case Direction::Down:
    return {0.0, -1.0, 0.0};
  case Direction::Up:
    return {0.0, 1.0, 0.0};
  case Direction::North:
    return {0.0, 0.0, -1.0};
  case Direction::South:
    return {0.0, 0.0, 1.0};
  case Direction::West:
    return {-1.0, 0.0, 0.0};
  case Direction::East:
    return {1.0, 0.0, 0.0};
  }
  return {};
}

Aabb hangingWallBox(Pos pos, Direction direction) {
  const double offset = -0.46875;
  Vec3 center = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5} +
                dirStepVec(direction) * offset;
  const double xs =
      (direction == Direction::West || direction == Direction::East) ? 0.0625
                                                                     : 0.75;
  const double ys =
      (direction == Direction::Down || direction == Direction::Up) ? 0.0625
                                                                   : 0.75;
  const double zs =
      (direction == Direction::North || direction == Direction::South) ? 0.0625
                                                                       : 0.75;
  return Aabb::ofSize(center, xs, ys, zs);
}

} // namespace

HangingEntity::HangingEntity(std::string typeName, Pos attachPos,
                             Direction direction)
    : Entity(std::move(typeName)), attachPos_(attachPos),
      attachDirection_(direction) {
  entityData_.define(kDataDirectionId, EntityDataSerializer::Direction,
                     attachDirection_);
  recalculateBoundingBox();
}

void HangingEntity::syncDataFields() {
  entityData_.set(kDataDirectionId, attachDirection_);
}

Aabb HangingEntity::calculateBoundingBox(Pos pos, Direction direction) const {
  return hangingWallBox(pos, direction);
}

void HangingEntity::recalculateBoundingBox() {
  const Aabb box = calculateBoundingBox(attachPos_, attachDirection_);
  const Vec3 center = box.getCenter();
  setPos(center.x, center.y - dimensions().height * 0.5, center.z);
}

bool HangingEntity::survives(World &world) const {
  const Pos supportPos = attachPos_.relative(opposite(attachDirection_));
  const BlockState support = world.getBlock(supportPos);
  return blocksMotion(support) || isDiodeBlock(support);
}

void HangingEntity::tick(World &world) {
  baseTick(world);
  if (++checkInterval_ >= 100) {
    checkInterval_ = 0;
    if (!isRemoved() && !survives(world)) {
      discard();
      if (world.rules.entityDrops)
        spawnAtLocation(world, itemStack(typeName(), 1));
    }
  }
}

void HangingEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "block_pos",
         makeIntArray({attachPos_.x, attachPos_.y, attachPos_.z}));
  addTag(compound, "Facing", intTag(1, static_cast<int>(attachDirection_)));
}

void HangingEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (const nbt::Tag *bp = field(compound, "block_pos")) {
    if (bp->isIntArray() && bp->asInts().size() == 3) {
      const auto &ints = bp->asInts();
      attachPos_ = {ints[0], ints[1], ints[2]};
    }
  }
  if (auto f = integerField(compound, "Facing"))
    attachDirection_ =
        static_cast<Direction>(std::clamp<std::int64_t>(*f, 0, 5));
  recalculateBoundingBox();
}

ItemFrame::ItemFrame(Pos attachPos, Direction direction)
    : ItemFrame("minecraft:item_frame", attachPos, direction) {}

ItemFrame::ItemFrame(std::string typeName, Pos attachPos, Direction direction)
    : HangingEntity(std::move(typeName), attachPos, direction) {
  entityData_.define(kDataItemId, EntityDataSerializer::ItemStack, framedItem_);
  entityData_.define(kDataRotationId, EntityDataSerializer::Int, rotation_);
  if (direction == Direction::North || direction == Direction::South ||
      direction == Direction::East || direction == Direction::West) {
    pitch = 0.0f;
    switch (direction) {
    case Direction::South:
      yaw = 0.0f;
      break;
    case Direction::West:
      yaw = 90.0f;
      break;
    case Direction::North:
      yaw = 180.0f;
      break;
    case Direction::East:
      yaw = 270.0f;
      break;
    default:
      break;
    }
  } else {
    pitch = direction == Direction::Up ? -90.0f : 90.0f;
    yaw = 0.0f;
  }
  oldYaw = yaw;
  oldPitch = pitch;
  recalculateBoundingBox();
}

GlowItemFrame::GlowItemFrame(Pos attachPos, Direction direction)
    : ItemFrame("minecraft:glow_item_frame", attachPos, direction) {}

Aabb ItemFrame::calculateBoundingBox(Pos pos, Direction direction) const {
  return hangingWallBox(pos, direction);
}

void ItemFrame::syncDataFields() {
  HangingEntity::syncDataFields();
  entityData_.set(kDataItemId, framedItem_);
  entityData_.set(kDataRotationId, rotation_);
}

void ItemFrame::setFramedItem(World &world, ItemStack stack) {
  if (!stack.empty())
    stack.count = 1;
  framedItem_ = std::move(stack);
  entityData_.set(kDataItemId, framedItem_);
  world.updateNeighbourForOutputSignal(attachPos_,
                                       world.getBlock(attachPos_).block());
}

void ItemFrame::setRotation(World &world, int rot) {
  rotation_ = ((rot % 8) + 8) % 8;
  entityData_.set(kDataRotationId, rotation_);
  world.updateNeighbourForOutputSignal(attachPos_,
                                       world.getBlock(attachPos_).block());
}

void ItemFrame::rotate(World &world) {
  if (!framedItem_.empty())
    setRotation(world, rotation_ + 1);
}

int ItemFrame::getAnalogOutput() const noexcept {
  return framedItem_.empty() ? 0 : (rotation_ % 8) + 1;
}

bool ItemFrame::hurt(World &world, DamageKind kind, float) {
  if (fixed)
    return false;
  if (kind != DamageKind::Explosion && !framedItem_.empty()) {
    if (world.rules.entityDrops)
      spawnAtLocation(world, framedItem_);
    setFramedItem(world, {});
    setRotation(world, 0);
    return true;
  }
  if (!isRemoved()) {
    discard();
    if (world.rules.entityDrops) {
      if (!framedItem_.empty())
        spawnAtLocation(world, framedItem_);
      spawnAtLocation(world, itemStack(std::string(frameItemId()), 1));
    }
    world.updateNeighbourForOutputSignal(attachPos_,
                                         world.getBlock(attachPos_).block());
  }
  return true;
}

void ItemFrame::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  HangingEntity::addAdditionalSaveData(compound);
  addTag(compound, "ItemRotation", intTag(1, rotation_));
  addTag(compound, "ItemDropChance", realTag(5, dropChance));
  addTag(compound, "Fixed", intTag(1, fixed ? 1 : 0));
  if (!framedItem_.empty())
    addTag(compound, "Item", encodeItemStackTag(framedItem_));
}

void ItemFrame::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  HangingEntity::readAdditionalSaveData(compound);
  if (const nbt::Tag *it = field(compound, "Item")) {
    ItemStack stack;
    if (decodeItemStackTag(*it, stack)) {
      if (!stack.empty())
        stack.count = 1;
      framedItem_ = std::move(stack);
      entityData_.set(kDataItemId, framedItem_);
    }
  }
  if (auto rot = integerField(compound, "ItemRotation")) {
    rotation_ = ((static_cast<int>(*rot) % 8) + 8) % 8;
    entityData_.set(kDataRotationId, rotation_);
  }
  if (auto dc = realField(compound, "ItemDropChance"))
    dropChance = static_cast<float>(*dc);
  if (auto fx = integerField(compound, "Fixed"))
    fixed = *fx != 0;
}

bool ItemFrame::readAdditionalSaveDataChecked(World &world,
                                              const nbt::Tag &compound,
                                              bool &unsupported,
                                              std::string &error) {
  (void)unsupported;
  (void)error;
  using namespace entity_nbt;
  HangingEntity::readAdditionalSaveData(compound);
  if (const nbt::Tag *it = field(compound, "Item")) {
    ItemStack stack;
    if (decodeItemStackTag(*it, stack))
      setFramedItem(world, std::move(stack));
  }
  if (auto rot = integerField(compound, "ItemRotation"))
    setRotation(world, static_cast<int>(*rot));
  if (auto dc = realField(compound, "ItemDropChance"))
    dropChance = static_cast<float>(*dc);
  if (auto fx = integerField(compound, "Fixed"))
    fixed = *fx != 0;
  return true;
}

} // namespace tuff
