#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <vector>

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
      dropItem(world);
    }
  }
}

void HangingEntity::dropItem(World &world) {
  if (world.rules.entityDrops)
    spawnAtLocation(world, itemStack(typeName(), 1));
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

bool ItemFrame::survives(World &world) const {
  return fixed || HangingEntity::survives(world);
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

bool ItemFrame::interact(World &world, ServerPlayer &player) {
  return interact(world, player, false);
}

bool ItemFrame::interact(World &world, ServerPlayer &player, bool offhand) {
  if (fixed)
    return false;
  const EquipmentSlot handSlot =
      offhand ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
  ItemStack held = player.getItemBySlot(handSlot);
  const bool frameHasItem = !framedItem_.empty();
  const bool hasHeldItem = !held.empty();
  if (!frameHasItem) {
    if (hasHeldItem && !isRemoved()) {
      if (held.is(Items::FILLED_MAP) && held.components &&
          held.components->mapId.has_value()) {
        if (const MapItemSavedData *data =
                world.getMapData(*held.components->mapId);
            data && data->decorations.size() >= 256) {
          return false;
        }
      }
      setFramedItem(world, held);
      world.playSound(isGlow() ? "minecraft:entity.glow_item_frame.add_item"
                               : "minecraft:entity.item_frame.add_item",
                      SoundSource::Neutral, position, 1.0f, 1.0f);
      world.gameEvent(GameEventId::BlockChange, position,
                      GameEventContext::of(&player));
      if (!player.creative) {
        --held.count;
        if (held.count <= 0)
          held = ItemStack{};
        player.setItemSlot(handSlot, std::move(held));
      }
      return true;
    }
    return false;
  }
  world.playSound(isGlow() ? "minecraft:entity.glow_item_frame.rotate_item"
                           : "minecraft:entity.item_frame.rotate_item",
                  SoundSource::Neutral, position, 1.0f, 1.0f);
  rotate(world);
  world.gameEvent(GameEventId::BlockChange, position,
                  GameEventContext::of(&player));
  return true;
}

bool ItemFrame::hurt(World &world, DamageKind kind, float) {
  if (fixed || isRemoved())
    return false;
  if (kind != DamageKind::Explosion && !framedItem_.empty()) {
    dropFrameItems(world, false);
    setRotation(world, 0);
  } else {
    discard();
    dropItem(world);
  }
  return true;
}

void ItemFrame::dropItem(World &world) {
  dropFrameItems(world, true);
}

void ItemFrame::dropFrameItems(World &world, bool includeFrame) {
  ItemStack displayed = std::move(framedItem_);
  setFramedItem(world, {});
  if (!world.rules.entityDrops)
    return;
  if (includeFrame)
    spawnAtLocation(world, itemStack(std::string(frameItemId()), 1));
  if (!displayed.empty() && world.random.nextFloat() < dropChance)
    spawnAtLocation(world, displayed);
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

// ===========================================================================
// PaintingEntity (`minecraft:painting`)
// ===========================================================================

namespace {

struct PaintingVariantSpec {
  std::string_view id;
  int width;
  int height;
};

constexpr std::array<PaintingVariantSpec, 51> kPaintingVariants = {{
    {"minecraft:kebab", 1, 1},
    {"minecraft:aztec", 1, 1},
    {"minecraft:alban", 1, 1},
    {"minecraft:aztec2", 1, 1},
    {"minecraft:bomb", 1, 1},
    {"minecraft:plant", 1, 1},
    {"minecraft:wasteland", 1, 1},
    {"minecraft:pool", 2, 1},
    {"minecraft:courbet", 2, 1},
    {"minecraft:sea", 2, 1},
    {"minecraft:sunset", 2, 1},
    {"minecraft:creebet", 2, 1},
    {"minecraft:wanderer", 1, 2},
    {"minecraft:graham", 1, 2},
    {"minecraft:match", 2, 2},
    {"minecraft:bust", 2, 2},
    {"minecraft:stage", 2, 2},
    {"minecraft:void", 2, 2},
    {"minecraft:skull_and_roses", 2, 2},
    {"minecraft:wither", 2, 2},
    {"minecraft:fighters", 4, 2},
    {"minecraft:pointer", 4, 4},
    {"minecraft:pigscene", 4, 4},
    {"minecraft:burning_skull", 4, 4},
    {"minecraft:skeleton", 4, 3},
    {"minecraft:earth", 2, 2},
    {"minecraft:wind", 2, 2},
    {"minecraft:water", 2, 2},
    {"minecraft:fire", 2, 2},
    {"minecraft:donkey_kong", 4, 3},
    {"minecraft:baroque", 2, 2},
    {"minecraft:humble", 2, 2},
    {"minecraft:meditative", 1, 1},
    {"minecraft:prairie_ride", 1, 2},
    {"minecraft:unpacked", 4, 4},
    {"minecraft:backyard", 3, 4},
    {"minecraft:bouquet", 3, 3},
    {"minecraft:cavebird", 3, 3},
    {"minecraft:changing", 4, 2},
    {"minecraft:cotan", 3, 3},
    {"minecraft:endboss", 3, 3},
    {"minecraft:fern", 3, 3},
    {"minecraft:finding", 4, 2},
    {"minecraft:lowmist", 4, 2},
    {"minecraft:orb", 4, 4},
    {"minecraft:owlemons", 3, 3},
    {"minecraft:passage", 4, 2},
    {"minecraft:pond", 3, 4},
    {"minecraft:sunflowers", 3, 3},
    {"minecraft:tides", 3, 3},
    {"minecraft:dennis", 3, 3},
}};

Direction normalizeHorizontalDirection(Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
  case Direction::South:
  case Direction::West:
  case Direction::East:
    return dir;
  default:
    return Direction::South;
  }
}

Direction counterClockWise(Direction dir) noexcept {
  switch (dir) {
  case Direction::North:
    return Direction::West;
  case Direction::West:
    return Direction::South;
  case Direction::South:
    return Direction::East;
  case Direction::East:
    return Direction::North;
  default:
    return Direction::East;
  }
}

int legacy2DFromDirection(Direction dir) noexcept {
  switch (dir) {
  case Direction::South:
    return 0;
  case Direction::West:
    return 1;
  case Direction::North:
    return 2;
  case Direction::East:
    return 3;
  default:
    return 0;
  }
}

Direction directionFromLegacy2D(int id) noexcept {
  switch (((id % 4) + 4) % 4) {
  case 0:
    return Direction::South;
  case 1:
    return Direction::West;
  case 2:
    return Direction::North;
  case 3:
    return Direction::East;
  default:
    return Direction::South;
  }
}

std::optional<Direction> directionFromFacingName(std::string_view name) noexcept {
  if (name == "south")
    return Direction::South;
  if (name == "west")
    return Direction::West;
  if (name == "north")
    return Direction::North;
  if (name == "east")
    return Direction::East;
  return std::nullopt;
}

float yawForDirection(Direction dir) noexcept {
  switch (dir) {
  case Direction::South:
    return 0.0f;
  case Direction::West:
    return 90.0f;
  case Direction::North:
    return 180.0f;
  case Direction::East:
    return 270.0f;
  default:
    return 0.0f;
  }
}

} // namespace

PaintingEntity::PaintingEntity(Pos attachPos, Direction direction,
                               std::string_view variant)
    : HangingEntity("minecraft:painting", attachPos,
                    normalizeHorizontalDirection(direction)),
      variantIndex_(variantIndexFromName(variant)) {
  entityData_.define(kDataPaintingVariantId,
                     EntityDataSerializer::PaintingVariant, variantIndex_);
  yaw = yawForDirection(attachDirection_);
  oldYaw = yaw;
  recalculateBoundingBox();
}

int PaintingEntity::variantIndexFromName(std::string_view name) noexcept {
  const std::string canonical = canonicalName(std::string(name));
  for (int i = 0; i < static_cast<int>(kPaintingVariants.size()); ++i) {
    if (kPaintingVariants[static_cast<std::size_t>(i)].id == canonical)
      return i;
  }
  return 0;
}

std::string_view PaintingEntity::variantNameFromIndex(int index) noexcept {
  if (index >= 0 && index < static_cast<int>(kPaintingVariants.size()))
    return kPaintingVariants[static_cast<std::size_t>(index)].id;
  return kPaintingVariants[0].id;
}

std::string_view PaintingEntity::variant() const noexcept {
  return variantNameFromIndex(variantIndex_);
}

void PaintingEntity::setVariant(std::string_view variantId) {
  setVariantIndex(variantIndexFromName(variantId));
}

void PaintingEntity::setVariantIndex(int index) {
  if (index < 0 || index >= static_cast<int>(kPaintingVariants.size()))
    index = 0;
  variantIndex_ = index;
  entityData_.set(kDataPaintingVariantId, variantIndex_);
  recalculateBoundingBox();
}

int PaintingEntity::paintingWidth() const noexcept {
  return kPaintingVariants[static_cast<std::size_t>(variantIndex_)].width;
}

int PaintingEntity::paintingHeight() const noexcept {
  return kPaintingVariants[static_cast<std::size_t>(variantIndex_)].height;
}

Aabb PaintingEntity::calculateBoundingBox(Pos pos, Direction direction) const {
  const Direction dir = normalizeHorizontalDirection(direction);
  const Vec3 attachedToWall =
      Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5} + dirStepVec(dir) * -0.46875;
  const int w = paintingWidth();
  const int h = paintingHeight();
  const double horizOffset = (w % 2 == 0) ? 0.5 : 0.0;
  const double vertOffset = (h % 2 == 0) ? 0.5 : 0.0;
  const Direction left = counterClockWise(dir);
  const Vec3 center = attachedToWall + dirStepVec(left) * horizOffset +
                      Vec3{0.0, vertOffset, 0.0};
  const bool xAxis = (dir == Direction::West || dir == Direction::East);
  const double xSize = xAxis ? 0.0625 : static_cast<double>(w);
  const double ySize = static_cast<double>(h);
  const double zSize = !xAxis ? 0.0625 : static_cast<double>(w);
  return Aabb::ofSize(center, xSize, ySize, zSize);
}

bool PaintingEntity::survives(World &world) const {
  const Aabb box = calculateBoundingBox(attachPos_, attachDirection_);
  if (!world.noCollision(box))
    return false;

  const Direction left = counterClockWise(attachDirection_);
  const Direction back = opposite(attachDirection_);
  const int w = paintingWidth();
  const int h = paintingHeight();
  const int minHoriz = -(w - 1) / 2;
  const int minVert = -(h - 1) / 2;
  for (int dh = 0; dh < w; ++dh) {
    for (int dv = 0; dv < h; ++dv) {
      const Vec3 step = dirStepVec(left) * static_cast<double>(minHoriz + dh);
      const Pos cellPos{attachPos_.x + static_cast<int>(std::lround(step.x)),
                        attachPos_.y + minVert + dv,
                        attachPos_.z + static_cast<int>(std::lround(step.z))};
      const BlockState support = world.getBlock(cellPos.relative(back));
      if (!blocksMotion(support) && !isDiodeBlock(support))
        return false;
    }
  }

  for (const Entity *other : world.entitiesIn(box)) {
    if (!other || other == this || other->isRemoved())
      continue;
    if (dynamic_cast<const HangingEntity *>(other) != nullptr)
      return false;
  }
  return true;
}

bool PaintingEntity::hurt(World &world, DamageKind kind, float damage) {
  return hurtServer(world, DamageSource::fromKind(kind), damage);
}

bool PaintingEntity::hurtServer(World &world, const DamageSource &source,
                                float) {
  if (isRemoved() || (invulnerable && !source.bypassesInvulnerability))
    return false;
  discard();
  world.playSound("minecraft:entity.painting.break", SoundSource::Neutral,
                  position, 1.0f, 1.0f);
  if (world.rules.entityDrops && !source.isCreativePlayer) {
    spawnAtLocation(world, itemStack("minecraft:painting", 1));
  }
  return true;
}

void PaintingEntity::syncDataFields() {
  HangingEntity::syncDataFields();
  entityData_.set(kDataPaintingVariantId, variantIndex_);
}

void PaintingEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "facing",
         intTag(1, legacy2DFromDirection(attachDirection_)));
  HangingEntity::addAdditionalSaveData(compound);
  addTag(compound, "variant", strTag(variant()));
}

void PaintingEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  HangingEntity::readAdditionalSaveData(compound);
  if (const nbt::Tag *f = field(compound, "facing")) {
    if (f->isInteger()) {
      attachDirection_ = directionFromLegacy2D(static_cast<int>(f->asNumber()));
    } else if (f->isString()) {
      if (auto d = directionFromFacingName(f->asStringView()))
        attachDirection_ = *d;
    }
  } else {
    attachDirection_ = normalizeHorizontalDirection(attachDirection_);
  }
  if (const nbt::Tag *v = field(compound, "variant"); v && v->isString()) {
    setVariant(v->asStringView());
  } else {
    setVariantIndex(0);
  }
  yaw = yawForDirection(attachDirection_);
  oldYaw = yaw;
  recalculateBoundingBox();
}

// ===========================================================================
// LeashFenceKnotEntity (`minecraft:leash_knot`)
// ===========================================================================

LeashFenceKnotEntity::LeashFenceKnotEntity(Pos attachPos)
    : Entity("minecraft:leash_knot"), attachPos_(attachPos) {
  setPos(attachPos_.x + 0.5, attachPos_.y + 0.375, attachPos_.z + 0.5);
  oldPosition = position;
}

bool LeashFenceKnotEntity::survives(World &world) const {
  return world.hasTag(world.getBlock(attachPos_), BlockTag::Fences);
}

void LeashFenceKnotEntity::detachAllLeashes(World &world, bool dropLeads) {
  const auto attachedToKnot = [this](const Entity &entity) {
    if (entity.isRemoved())
      return false;
    if (const auto holder = entity.getLeashHolder())
      return holder.get() == this;
    const auto *mob = dynamic_cast<const Mob *>(&entity);
    return mob && mob->isLeashed() && mob->leashHolderUuid() == uuid;
  };

  std::vector<std::shared_ptr<Entity>> attached;
  for (const auto &entity : world.entities) {
    if (entity && attachedToKnot(*entity))
      attached.push_back(entity);
  }
  for (const auto &entity : attached) {
    if (!attachedToKnot(*entity))
      continue;
    entity->removeLeash(world);
    if (dropLeads && world.rules.entityDrops)
      entity->spawnAtLocation(world, itemStack(Items::LEAD, 1));
  }
}

void LeashFenceKnotEntity::tick(World &world) {
  baseTick(world);
  if (++checkInterval_ >= 100) {
    checkInterval_ = 0;
    if (!isRemoved() && !survives(world)) {
      detachAllLeashes(world, world.rules.entityDrops);
      world.playSound("minecraft:entity.leash_knot.break", SoundSource::Neutral,
                      position, 1.0f, 1.0f);
      discard();
    }
  }
}

bool LeashFenceKnotEntity::interact(World &world, ServerPlayer &player) {
  const ItemStack &held = player.getItemBySlot(EquipmentSlot::MainHand);
  if (!held.empty() && held.is(Items::SHEARS)) {
    detachAllLeashes(world, world.rules.entityDrops && !player.creative);
    world.playSound("minecraft:entity.leash_knot.break", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    discard();
    return true;
  }

  bool attachedMob = false;
  for (const auto &ent : world.entities) {
    if (!ent || ent->isRemoved())
      continue;
    auto *mob = dynamic_cast<Mob *>(ent.get());
    if (!mob || !mob->isLeashed())
      continue;
    if (mob->leashHolderUuid() == player.uuid) {
      mob->setLeashHolderUuid(uuid);
      attachedMob = true;
    }
  }

  bool transferred = false;
  if (!attachedMob && !player.isShiftKeyDown()) {
    for (const auto &ent : world.entities) {
      if (!ent || ent->isRemoved())
        continue;
      auto *mob = dynamic_cast<Mob *>(ent.get());
      if (!mob || !mob->isLeashed())
        continue;
      if (mob->leashHolderUuid() == uuid) {
        mob->setLeashHolderUuid(player.uuid);
        transferred = true;
      }
    }
  }

  if (!attachedMob && !transferred) {
    detachAllLeashes(world, world.rules.entityDrops && !player.creative);
    world.playSound("minecraft:entity.leash_knot.break", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    discard();
    return true;
  }

  world.playSound("minecraft:entity.leash_knot.place", SoundSource::Neutral,
                  position, 1.0f, 1.0f);
  return true;
}

bool LeashFenceKnotEntity::hurt(World &world, DamageKind kind, float damage) {
  return hurtServer(world, DamageSource::fromKind(kind), damage);
}

bool LeashFenceKnotEntity::hurtServer(World &world, const DamageSource &source,
                                      float) {
  if (isRemoved() || (invulnerable && !source.bypassesInvulnerability))
    return false;
  detachAllLeashes(world, world.rules.entityDrops && !source.isCreativePlayer);
  world.playSound("minecraft:entity.leash_knot.break", SoundSource::Neutral,
                  position, 1.0f, 1.0f);
  discard();
  return true;
}

void LeashFenceKnotEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  (void)compound;
}

void LeashFenceKnotEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  if (const nbt::Tag *bp = entity_nbt::field(compound, "block_pos");
      bp && bp->isIntArray() && bp->asInts().size() == 3) {
    const auto &ints = bp->asInts();
    attachPos_ = {ints[0], ints[1], ints[2]};
    setPos(attachPos_.x + 0.5, attachPos_.y + 0.375, attachPos_.z + 0.5);
    return;
  }
  attachPos_ = blockPosition();
}

std::shared_ptr<LeashFenceKnotEntity>
LeashFenceKnotEntity::getKnot(World &world, Pos pos) {
  const Aabb box{pos.x - 1.0, pos.y - 1.0, pos.z - 1.0,
                 pos.x + 1.0, pos.y + 1.0, pos.z + 1.0};
  for (Entity *ent : world.entitiesIn(box)) {
    if (!ent || ent->isRemoved())
      continue;
    if (auto *knot = dynamic_cast<LeashFenceKnotEntity *>(ent)) {
      if (knot->attachPos() == pos) {
        return std::dynamic_pointer_cast<LeashFenceKnotEntity>(
            knot->weak_from_this().lock());
      }
    }
  }
  return nullptr;
}

std::shared_ptr<LeashFenceKnotEntity>
LeashFenceKnotEntity::createKnot(World &world, Pos pos) {
  auto knot = std::make_shared<LeashFenceKnotEntity>(pos);
  world.addEntity(knot);
  return knot;
}

std::shared_ptr<LeashFenceKnotEntity>
LeashFenceKnotEntity::getOrCreateKnot(World &world, Pos pos) {
  if (auto existing = getKnot(world, pos))
    return existing;
  return createKnot(world, pos);
}

} // namespace tuff
