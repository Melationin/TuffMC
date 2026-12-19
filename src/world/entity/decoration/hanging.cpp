#include "world/entity/internal.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/entity/decorative_entities.hpp"
#include "tuff/world/entity/item/item_entity.hpp"
#include "tuff/world/entity/mob_base.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/block/redstone.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_border.hpp"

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

Aabb hangingWallBox(Pos pos, Direction direction, double size = 0.75) {
  const double offset = -0.46875;
  Vec3 center = Vec3{pos.x + 0.5, pos.y + 0.5, pos.z + 0.5} +
                dirStepVec(direction) * offset;
  const double xs =
      (direction == Direction::West || direction == Direction::East) ? 0.0625
                                                                     : size;
  const double ys =
      (direction == Direction::Down || direction == Direction::Up) ? 0.0625
                                                                   : size;
  const double zs =
      (direction == Direction::North || direction == Direction::South) ? 0.0625
                                                                       : size;
  return Aabb::ofSize(center, xs, ys, zs);
}

float yawForDirection(Direction dir) noexcept {
  switch (dir) {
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

bool decoration::isInvulnerableToBase(const Entity &entity,
                                     const DamageSource &source) {
  return entity.isRemoved() ||
         (entity.isInvulnerable() && !source.bypassesInvulnerability &&
          !source.isCreativePlayer) ||
         (source.isFire && entity.fireImmune()) ||
         (source.isFall &&
          entity.tagBundle().hasTag(entity.typeName(),
                                    EntityTypeTag::FallDamageImmune));
}

HangingEntity::HangingEntity(std::string typeName, Pos attachPos,
                             Direction direction)
    : Entity(std::move(typeName)), attachPos_(attachPos),
      attachDirection_(direction) {
  entityData_.define(kDataDirectionId, EntityDataSerializer::Direction,
                     attachDirection_);
  recalculateBoundingBox();
}

void HangingEntity::setPos(double x, double y, double z) {
  const Vec3 destination{x, y, z};
  if ((destination - wallBox_.getCenter()).lengthSqr() > 1.0e-8) {
    position = destination;
    attachPos_ = blockPosition();
    recalculateBoundingBox();
  }
}

void HangingEntity::syncDataFields() {
  entityData_.set(kDataDirectionId, attachDirection_);
  // Movement through Entity::setPos can leave the wall box at the old anchor.
  setPos(position);
}

Aabb HangingEntity::calculateBoundingBox(Pos pos, Direction direction) const {
  return hangingWallBox(pos, direction);
}

void HangingEntity::recalculateBoundingBox() {
  wallBox_ = calculateBoundingBox(attachPos_, attachDirection_);
  Entity::setPos(wallBox_.getCenter());
  syncSectionBoundingBox();
}

void HangingEntity::setDirection(Direction direction) {
  attachDirection_ = direction;
  entityData_.set(kDataDirectionId, direction);
  yaw = oldYaw = yawForDirection(direction);
  pitch = oldPitch = direction == Direction::Up ? -90.0f
                     : direction == Direction::Down ? 90.0f : 0.0f;
  recalculateBoundingBox();
}

bool HangingEntity::canCoexist(World &world, const Aabb &box,
                               bool allowSameType) const {
  for (const Entity *other : world.entitiesIn(box)) {
    const auto *hanging = dynamic_cast<const HangingEntity *>(other);
    if (hanging && hanging != this && !hanging->isRemoved() &&
        (hanging->attachDirection() == attachDirection_ ||
         (!allowSameType && hanging->typeName() == typeName()))) {
      return false;
    }
  }
  return true;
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
  if (const auto f = integerField(compound, "Facing"); f && *f >= 0 && *f <= 5)
    setDirection(static_cast<Direction>(*f));
  else
    setDirection(attachDirection_);
}

ItemFrame::ItemFrame(Pos attachPos, Direction direction)
    : ItemFrame("minecraft:item_frame", attachPos, direction) {}

ItemFrame::ItemFrame(std::string typeName, Pos attachPos, Direction direction)
    : HangingEntity(std::move(typeName), attachPos, direction) {
  entityData_.define(kDataItemId, EntityDataSerializer::ItemStack, framedItem_);
  entityData_.define(kDataRotationId, EntityDataSerializer::Int, rotation_);
  setDirection(direction);
}

GlowItemFrame::GlowItemFrame(Pos attachPos, Direction direction)
    : ItemFrame("minecraft:glow_item_frame", attachPos, direction) {}

Aabb ItemFrame::calculateBoundingBox(Pos pos, Direction direction) const {
  const bool hasMap = !framedItem_.empty() && framedItem_.components &&
                      framedItem_.components->has(ComponentId::MapId);
  return hangingWallBox(pos, direction, hasMap ? 1.0 : 0.75);
}

bool ItemFrame::survives(World &world) const {
  if (fixed)
    return true;
  const Aabb popBox = hangingWallBox(attachPos_, attachDirection_);
  if (world.hasBlockCollision(popBox, this) ||
      !world.worldBorder().isWithinBounds(popBox))
    return false;
  const BlockState support =
      world.getBlock(attachPos_.relative(opposite(attachDirection_)));
  const bool horizontal =
      attachDirection_ == Direction::North ||
      attachDirection_ == Direction::South ||
      attachDirection_ == Direction::West || attachDirection_ == Direction::East;
  return (blocksMotion(support) || (horizontal && isDiodeBlock(support))) &&
         canCoexist(world, popBox, true);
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
  recalculateBoundingBox();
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
      if (const auto *mid = (held.is(Items::FILLED_MAP) && held.components)
                                ? held.components->get<ComponentId::MapId>()
                                : nullptr) {
        if (const MapItemSavedData *data = world.getMapData(*mid);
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

bool ItemFrame::hurt(World &world, DamageKind kind, float damage) {
  return hurtServer(world, DamageSource::fromKind(kind), damage);
}

bool ItemFrame::hurtServer(World &world, const DamageSource &source, float) {
  if (decoration::isInvulnerableToBase(*this, source))
    return false;

  if (fixed && !source.bypassesInvulnerability && !source.isCreativePlayer)
    return false;
  if (!fixed && !source.isExplosion && !framedItem_.empty()) {
    dropFrameItems(world, false, source.isCreativePlayer);
    world.gameEvent(GameEventId::BlockChange, position,
                    GameEventContext::of(source.causingEntity));
    world.playSound(isGlow() ? "minecraft:entity.glow_item_frame.remove_item"
                             : "minecraft:entity.item_frame.remove_item",
                    SoundSource::Neutral, position, 1.0f, 1.0f);
    return true;
  }
  if (!world.rules.mobGriefing &&
      dynamic_cast<const Mob *>(source.causingEntity))
    return false;
  kill(world);
  dropFrameItems(world, true, source.isCreativePlayer);
  return true;
}

void ItemFrame::dropItem(World &world) {
  dropFrameItems(world, true, false);
}

void ItemFrame::dropFrameItems(World &world, bool includeFrame, bool creative) {
  if (fixed)
    return;
  ItemStack displayed = std::move(framedItem_);
  setFramedItem(world, {});
  if (!world.rules.entityDrops || creative)
    return;
  if (includeFrame)
    spawnAtLocation(world, itemStack(std::string(frameItemId()), 1));
  if (!displayed.empty() && getRandom().nextFloat() < dropChance)
    spawnAtLocation(world, displayed);
}

void ItemFrame::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  HangingEntity::addAdditionalSaveData(compound);
  addTag(compound, "ItemRotation", intTag(1, rotation_));
  addTag(compound, "ItemDropChance", realTag(5, dropChance));
  addTag(compound, "Fixed", intTag(1, fixed ? 1 : 0));
  addTag(compound, "Invisible", intTag(1, isInvisible() ? 1 : 0));
  if (!framedItem_.empty())
    addTag(compound, "Item", encodeItemStackTag(framedItem_));
}

void ItemFrame::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  framedItem_ = {};
  rotation_ = 0;
  fixed = false;
  setInvisible(false);
  attachDirection_ = Direction::Down;

  if (const nbt::Tag *it = field(compound, "Item");
      it && decodeItemStackTag(*it, framedItem_)) {
    framedItem_.count = 1;
  }
  if (const auto rot = integerField(compound, "ItemRotation"))
    rotation_ = static_cast<int>((*rot % 8 + 8) % 8);
  dropChance = static_cast<float>(realField(compound, "ItemDropChance").value_or(1.0));
  fixed = integerField(compound, "Fixed").value_or(0) != 0;
  setInvisible(integerField(compound, "Invisible").value_or(0) != 0);
  HangingEntity::readAdditionalSaveData(compound);
  syncDataFields();
}

bool ItemFrame::readAdditionalSaveDataChecked(World &world,
                                              const nbt::Tag &compound,
                                              bool &unsupported,
                                              std::string &error) {
  (void)unsupported;
  (void)error;
  (void)world;
  readAdditionalSaveData(compound);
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

} // namespace

PaintingEntity::PaintingEntity(Pos attachPos, Direction direction,
                               std::string_view variant)
    : HangingEntity("minecraft:painting", attachPos,
                    normalizeHorizontalDirection(direction)) {
  entityData_.define(kDataPaintingVariantId,
                     EntityDataSerializer::PaintingVariant, variantIndex_);
  setDirection(attachDirection_);
  setVariant(variant);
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
  return variantId_;
}

void PaintingEntity::setVariant(std::string_view variantId) {
  const int index = variantIndexFromName(variantId);
  const auto builtinId = variantNameFromIndex(index);
  if (canonicalName(std::string(variantId)) == builtinId) {
    setVariantIndex(index);
    return;
  }
  // The built-in table supplies fallback geometry and metadata for custom IDs.
  variantId_ = variantId;
  variantIndex_ = index;
  entityData_.set(kDataPaintingVariantId, variantIndex_);
  recalculateBoundingBox();
}

void PaintingEntity::setVariantIndex(int index) {
  if (index < 0 || index >= static_cast<int>(kPaintingVariants.size()))
    index = 0;
  variantIndex_ = index;
  variantId_ = variantNameFromIndex(index);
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
  const Aabb box = boundingBox();
  if (world.hasBlockCollision(box, this))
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

  return canCoexist(world, box, false);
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
  attachDirection_ = Direction::South;
  HangingEntity::readAdditionalSaveData(compound);
  Direction direction = normalizeHorizontalDirection(attachDirection_);
  if (const nbt::Tag *f = field(compound, "facing")) {
    if (f->isInteger()) {
      direction = directionFromLegacy2D(static_cast<int>(f->asNumber() % 4));
    } else if (f->isString()) {
      if (auto d = directionFromFacingName(f->asStringView()))
        direction = *d;
    }
  }
  setDirection(direction);
  if (const nbt::Tag *v = field(compound, "variant"); v && v->isString()) {
    setVariant(v->asStringView());
  } else {
    setVariantIndex(0);
  }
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

bool LeashFenceKnotEntity::detachAllLeashes(World &world, bool dropLeads) {
  const Aabb scanBox = Aabb::ofSize(boundingBox().getCenter(), 32, 32, 32);
  std::vector<std::shared_ptr<Entity>> toDetach;
  std::vector<std::shared_ptr<Mob>> legacyToDetach;
  for (Entity *entity : world.entitiesIn(scanBox)) {
    if (!entity || entity->isRemoved())
      continue;
    if (entity->getLeashHolder().get() == this) {
      if (auto shared = entity->weak_from_this().lock())
        toDetach.push_back(std::move(shared));
      continue;
    }
    if (auto *mob = dynamic_cast<Mob *>(entity);
        mob && mob->leashHolderUuid() == uuid) {
      if (auto shared =
              std::dynamic_pointer_cast<Mob>(mob->weak_from_this().lock()))
        legacyToDetach.push_back(std::move(shared));
    }
  }
  const bool shouldDrop = dropLeads && world.rules.entityDrops;
  bool detached = false;
  for (const auto &entity : toDetach) {
    if (entity && !entity->isRemoved() &&
        entity->getLeashHolder().get() == this) {
      entity->dropLeash(world, true, shouldDrop);
      detached = true;
    }
  }
  for (const auto &mob : legacyToDetach) {
    if (mob && !mob->isRemoved() && mob->leashHolderUuid() == uuid) {
      mob->setLeashed(false);
      mob->setLeashHolderUuid(std::nullopt);
      if (shouldDrop)
        mob->spawnAtLocation(world, ItemStack(Items::LEAD, 1));
      detached = true;
    }
  }
  return detached;
}

void LeashFenceKnotEntity::notifyLeasheeRemoved(Entity &) {
  World *world = lastWorldPtr();
  if (!world || isRemoved())
    return;
  const Aabb scanBox = Aabb::ofSize(boundingBox().getCenter(), 32, 32, 32);
  if (std::ranges::none_of(world->entitiesIn(scanBox), [this](const Entity *entity) {
        return !entity->isRemoved() && entity->getLeashHolder().get() == this;
      })) {
    discard();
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
  return interact(world, player, false);
}

bool LeashFenceKnotEntity::interact(World &world, ServerPlayer &player,
                                   bool offhand) {
  if (isRemoved())
    return false;
  const EquipmentSlot handSlot =
      offhand ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
  ItemStack held = player.getItemBySlot(handSlot);
  if (held.is(Items::SHEARS) && detachAllLeashes(world, !player.creative)) {
    world.playSound("minecraft:item.shears.snip", SoundSource::Neutral,
                    position, 1.0f, 1.0f);
    if (held.hurtAndBreak(1, player.creative, &world.random))
      world.broadcastEntityEvent(player, entityEventForEquipmentBreak(handSlot));
    player.setItemSlot(handSlot, std::move(held));
    return true;
  }

  const auto transferLeashes = [&world](Entity &from, Entity &to) {
    const Aabb scanBox = Aabb::ofSize(from.boundingBox().getCenter(), 32, 32, 32);
    bool transferred = false;
    for (Entity *entity : world.entitiesIn(scanBox)) {
      if (!entity->isRemoved() && entity->getLeashHolder().get() == &from &&
          entity->leashDistanceTo(to) <= 10.0 &&
          entity->canHaveALeashAttachedTo(to)) {
        entity->setLeashedTo(to);
        transferred = true;
      }
    }
    return transferred;
  };
  if (!transferLeashes(player, *this) &&
      (player.isShiftKeyDown() || !transferLeashes(*this, player)))
    return Entity::interact(world, player);

  world.gameEvent(GameEventId::BlockAttach, position, GameEventContext::of(&player));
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
