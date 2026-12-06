#include "world/entity/internal.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/world/item/bundle.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tuff {

ItemEntity::ItemEntity(World &world, Vec3 pos, ItemStack stack)
    : ItemEntity(world, pos, std::move(stack),
                 Vec3{world.random.nextDouble() * 0.2 - 0.1, 0.2,
                      world.random.nextDouble() * 0.2 - 0.1}) {}

ItemEntity::ItemEntity(World &world, Vec3 pos, ItemStack stack, Vec3 motion,
                       RestoreFromStorageTag)
    : Entity("minecraft:item"), item(std::move(stack)) {
  (void)world;
  // 26.1 ItemEntity.defineSynchedData 默认值为 ItemStack.EMPTY；
  // 必须先以空栈定义默认值再 set 当前物品，确保 getNonDefaultValues() 在生成时向客户端同步槽位 8。
  entityData_.define(kDataItemId, EntityDataSerializer::ItemStack, ItemStack{});
  entityData_.set(kDataItemId, item);
  setPos(pos);
  setDeltaMovement(motion);
  oldPosition = position;
}

ItemEntity::ItemEntity(World &world, Vec3 pos, ItemStack stack, Vec3 motion)
    : Entity("minecraft:item"), item(std::move(stack)) {
  entityData_.define(kDataItemId, EntityDataSerializer::ItemStack, ItemStack{});
  entityData_.set(kDataItemId, item);
  setPos(pos);
  setDeltaMovement(motion);
  yaw = world.random.nextFloat() * 360.0f;
  bobOffs = world.random.nextFloat() * static_cast<float>(std::numbers::pi) *
            2.0f;
  oldPosition = position;
}

void ItemEntity::syncDataFields() {
  entityData_.set(kDataItemId, item);
}

void ItemEntity::setFluidMovement(double multiplier) {
  deltaMovement.x *= multiplier;
  deltaMovement.y += deltaMovement.y < 0.06 ? 5.0e-4 : 0.0;
  deltaMovement.z *= multiplier;
}

bool ItemEntity::isMergable() const {
  return !isRemoved() && pickupDelay != 32767 && age != -32768 && age < 6000 &&
         item.count < item.maxStackSize();
}

namespace {

bool damageSourceMatchesResistanceTag(const DamageSource &source,
                                      std::string_view rawTag) {
  if (!rawTag.empty() && rawTag.front() == '#')
    rawTag.remove_prefix(1);
  constexpr std::string_view kPrefix = "minecraft:";
  if (rawTag.starts_with(kPrefix))
    rawTag.remove_prefix(kPrefix.size());
  if (rawTag == "is_fire")
    return source.isFire || source.kind == DamageKind::Fire ||
           source.kind == DamageKind::Lava ||
           source.kind == DamageKind::HotFloor;
  if (rawTag == "is_explosion")
    return source.isExplosion || source.kind == DamageKind::Explosion;
  if (rawTag == "is_lightning")
    return source.isLightning || source.kind == DamageKind::LightningBolt;
  if (rawTag == "is_projectile")
    return source.isProjectile || source.kind == DamageKind::Projectile;
  if (rawTag == "is_fall")
    return source.isFall || source.kind == DamageKind::Fall ||
           source.kind == DamageKind::EnderPearl;
  if (rawTag == "is_freezing")
    return source.isFreezing || source.kind == DamageKind::Freeze;
  if (rawTag == "bypasses_invulnerability")
    return source.bypassesInvulnerability;
  return false;
}

// Matches ItemStack.canBeHurtBy (ItemStack.java:1105-1108) and built-in
// DataComponents.DAMAGE_RESISTANT defaults (fireResistant items & Items.NETHER_STAR).
bool itemStackCanBeHurtBy(const ItemStack &stack, const DamageSource &source) {
  if (stack.empty())
    return false;
  if (stack.components) {
    if (stack.components->isComponentRemoved("minecraft:damage_resistant"))
      return true;
    const auto it =
        stack.components->extraComponents.find("minecraft:damage_resistant");
    if (it != stack.components->extraComponents.end() &&
        it->second.isCompound()) {
      if (const nbt::Tag *types = it->second.get("types")) {
        if (types->isString())
          return !damageSourceMatchesResistanceTag(source,
                                                   types->asStringView());
        if (types->isList()) {
          for (const nbt::Tag &entry : types->asList()) {
            if (entry.isString() &&
                damageSourceMatchesResistanceTag(source, entry.asStringView()))
              return false;
          }
          return true;
        }
      }
      return true;
    }
  }
  const Item *it = stack.item();
  if (!it)
    return true;
  if (it->fireResistant() &&
      damageSourceMatchesResistanceTag(source, "is_fire"))
    return false;
  if (it == &Items::NETHER_STAR &&
      damageSourceMatchesResistanceTag(source, "is_explosion"))
    return false;
  return true;
}

void onContainerDestroyed(World &world, Vec3 pos,
                          const std::vector<ItemStack> &contents) {
  for (const ItemStack &inner : contents) {
    if (inner.empty())
      continue;
    world.addEntity(std::make_shared<ItemEntity>(world, pos, inner));
  }
}

} // namespace

bool ItemEntity::fireImmune() const {
  if (!item.empty() &&
      !itemStackCanBeHurtBy(item, DamageSource::fromKind(DamageKind::Fire)))
    return true;
  return Entity::fireImmune();
}

bool ItemEntity::dampensVibrations() const {
  if (item.empty())
    return false;
  return itemHasTag(item.id(), "minecraft:dampens_vibrations").value_or(false);
}

bool ItemEntity::hurt(World &world, DamageKind kind, float damage) {
  return hurtServer(world, DamageSource::fromKind(kind), damage);
}

bool ItemEntity::hurtServer(World &world, const DamageSource &source,
                            float damage) {
  // Matches ItemEntity.hurtServer (ItemEntity.java:279-297) and
  // Entity.isInvulnerableToBase (Entity.java:2951-2956).
  if (isRemoved() || item.empty())
    return false;
  if (isInvulnerable() && !source.bypassesInvulnerability &&
      !source.isCreativePlayer) {
    return false;
  }
  if ((source.isFire || source.kind == DamageKind::Fire ||
       source.kind == DamageKind::Lava ||
       source.kind == DamageKind::HotFloor) &&
      fireImmune()) {
    return false;
  }
  if (!world.rules.mobGriefing && source.causingEntity != nullptr &&
      dynamic_cast<const Mob *>(source.causingEntity) != nullptr) {
    return false;
  }
  if (!itemStackCanBeHurtBy(item, source))
    return false;
  hurtMarked = true;
  health = static_cast<int>(health - damage);
  world.gameEvent(GameEventId::EntityDamage, position,
                  GameEventContext::of(source.causingEntity));
  if (health <= 0) {
    if (item.components) {
      const bool isBlockItem =
          item.item() != nullptr && item.item()->primaryBlock() != nullptr;
      if (isBundleItem(item) && !item.components->bundleContents.empty()) {
        std::vector<ItemStack> contents = item.components->bundleContents;
        ItemComponentData cleared = *item.components;
        cleared.bundleContents.clear();
        item = withItemComponents(std::move(item), std::move(cleared));
        onContainerDestroyed(world, position, contents);
      } else if (isBlockItem && !item.components->containerItems.empty()) {
        std::vector<ItemStack> contents = item.components->containerItems;
        ItemComponentData cleared = *item.components;
        cleared.containerItems.clear();
        item = withItemComponents(std::move(item), std::move(cleared));
        onContainerDestroyed(world, position, contents);
      }
    }
    discard();
  }
  return true;
}

void ItemEntity::tryToMerge(World &world, ItemEntity &other) {
  if (owner != other.owner)
    return;
  if (other.isMergable() && item.isSameItemSameComponents(other.item) &&
      item.count + other.item.count <= other.item.maxStackSize()) {
    ItemEntity *to;
    ItemEntity *from;
    if (other.item.count < item.count) {
      to = this;
      from = &other;
    } else {
      to = &other;
      from = this;
    }
    int max = to->item.maxStackSize();
    int delta = std::min(std::min(max, 64) - to->item.count, from->item.count);
    to->item.count += delta;
    from->item.count -= delta;
    to->pickupDelay = std::max(to->pickupDelay, from->pickupDelay);
    to->age = std::min(to->age, from->age);
    to->syncDataFields();
    if (from->item.count <= 0)
      from->discard();
    else
      from->syncDataFields();
  }
  (void)world;
}

void ItemEntity::mergeWithNeighbours(World &world) {
  if (!isMergable())
    return;
  auto box = boundingBox().inflate(0.5, 0.0, 0.5);
  world.forEachEntityInFlags(
      box, static_cast<std::uint8_t>(EntitySectionFlag::Item),
      [&](Entity &entity) -> bool {
        if (&entity == this || !entity.isItemEntity())
          return true;
        auto &other = static_cast<ItemEntity &>(entity);
        if (!other.isMergable())
          return true;
        tryToMerge(world, other);
        return !isRemoved();
      });
}

void ItemEntity::playerTouch(World &world, ServerPlayer &player) {
  if (pickupDelay != 0 || item.empty())
    return;
  if (owner.has_value() && *owner != player.uuid)
    return;
  const int originalCount = item.count;
  int accepted = originalCount;
  if (player.onItemPickup)
    accepted = std::clamp(player.onItemPickup(item), 0, originalCount);
  if (accepted <= 0)
    return;
  // Matches ItemEntity.playerTouch (ItemEntity.java:333-343):
  // report pre-pickup orgCount to entityTakenObserver even on partial pickup.
  if (world.observers().entityTakenObserver)
    world.observers().entityTakenObserver(player.id, id, originalCount);
  item.count -= accepted;
  if (item.count <= 0)
    discard();
  else
    syncDataFields();
}

void ItemEntity::tick(World &world) {
  if (item.empty()) {
    discard();
    return;
  }
  baseTick(world);
  if (isRemoved())
    return;
  if (pickupDelay > 0 && pickupDelay != 32767)
    --pickupDelay;
  oldPosition = position;
  if (isInWater(world) && fluidHeight(world, false) > 0.1)
    setFluidMovement(0.99);
  else if (isInLava(world) && fluidHeight(world, true) > 0.1)
    setFluidMovement(0.95);
  else if (!isNoGravity())
    deltaMovement.y -= 0.04;
  if (isRemoved())
    return;
  noPhysics = !world.noCollision(boundingBox().deflate(1.0e-7));
  if (noPhysics)
    moveTowardsClosestSpace(
        world, position.x, (boundingBox().minY + boundingBox().maxY) / 2.0,
        position.z);
  if (onGround && deltaMovement.horizontalDistanceSqr() <= 1.0e-5 &&
      (tickCount + id) % 4 != 0) {
    applyEffectsFromBlocksForLastMovements(world);
  } else {
    move(world, deltaMovement);
    if (position.x != oldPosition.x || position.y != oldPosition.y ||
        position.z != oldPosition.z)
      world.wakeHopperItemWatchers(position);
    applyEffectsFromBlocks(world);
    if (isRemoved())
      return;
    double friction = 0.98;
    if (onGround) {
      friction =
          blockMetadata(
              world.getBlock(getBlockPosBelowThatAffectsMyMovement(world)))
              .friction *
          0.98;
    }
    deltaMovement = deltaMovement.multiply(friction, 0.98, friction);
    if (onGround && deltaMovement.y < 0)
      deltaMovement.y *= -0.5;
  }
  bool moved = static_cast<int>(std::floor(oldPosition.x)) !=
                   static_cast<int>(std::floor(position.x)) ||
               static_cast<int>(std::floor(oldPosition.y)) !=
                   static_cast<int>(std::floor(position.y)) ||
               static_cast<int>(std::floor(oldPosition.z)) !=
                   static_cast<int>(std::floor(position.z));
  int rate = moved ? 2 : 40;
  if (tickCount % rate == 0 && isMergable())
    mergeWithNeighbours(world);
  if (age != -32768)
    ++age;
  updateFluidInteraction(world);
  if (age >= 6000)
    discard();
}

void ItemEntity::addAdditionalSaveData(nbt::Tag &compound) const {
  using namespace entity_nbt;
  addTag(compound, "Health", intTag(2, health));
  addTag(compound, "Age", intTag(2, age));
  addTag(compound, "PickupDelay", intTag(2, pickupDelay));
  if (thrower.has_value())
    addTag(compound, "Thrower",
           makeIntArray({(*thrower)[0], (*thrower)[1], (*thrower)[2],
                         (*thrower)[3]}));
  if (owner.has_value())
    addTag(compound, "Owner",
           makeIntArray(
               {(*owner)[0], (*owner)[1], (*owner)[2], (*owner)[3]}));
  addTag(compound, "Item", encodeItemStackTag(item));
}

void ItemEntity::readAdditionalSaveData(const nbt::Tag &compound) {
  using namespace entity_nbt;
  if (const nbt::Tag *itemTag = field(compound, "Item")) {
    ItemStack stack;
    if (decodeItemStackTag(*itemTag, stack)) {
      item = std::move(stack);
      syncDataFields();
    }
  }
  if (auto a = integerField(compound, "Age"))
    age = static_cast<int>(*a);
  if (auto pd = integerField(compound, "PickupDelay"))
    pickupDelay = static_cast<int>(*pd);
  if (auto h = integerField(compound, "Health"))
    health = static_cast<int>(*h);
  if (const nbt::Tag *th = field(compound, "Thrower")) {
    if (th->isIntArray() && th->asInts().size() == 4) {
      const auto &ints = th->asInts();
      thrower = std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
    }
  }
  if (const nbt::Tag *ow = field(compound, "Owner")) {
    if (ow->isIntArray() && ow->asInts().size() == 4) {
      const auto &ints = ow->asInts();
      owner = std::array<std::int32_t, 4>{ints[0], ints[1], ints[2], ints[3]};
    }
  }
}

bool ItemEntity::readAdditionalSaveDataChecked(World &world,
                                               const nbt::Tag &compound,
                                               bool &unsupported,
                                               std::string &error) {
  (void)world;
  using namespace entity_nbt;
  const nbt::Tag *itemTag = field(compound, "Item");
  ItemStack stack;
  if (!itemTag || !decodeItemStackTag(*itemTag, stack)) {
    unsupported = false;
    error = "item entity missing valid Item stack";
    return false;
  }
  if (const nbt::Tag *th = field(compound, "Thrower")) {
    if (!th->isIntArray() || th->asInts().size() != 4) {
      unsupported = false;
      error = "item entity Thrower must be IntArray[4]";
      return false;
    }
  }
  if (const nbt::Tag *ow = field(compound, "Owner")) {
    if (!ow->isIntArray() || ow->asInts().size() != 4) {
      unsupported = false;
      error = "item entity Owner must be IntArray[4]";
      return false;
    }
  }
  readAdditionalSaveData(compound);
  return true;
}

} // namespace tuff
