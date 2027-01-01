#ifdef TUFF_PLUGIN_LOADER
#include "mods/plugin_loader/bridge/action.hpp"
#include "mods/plugin_loader/bridge/combat.hpp"
#endif
#ifdef TUFF_CARPET
#include "mods/carpet/gameplay.hpp"
#endif
#include "tuff/world/entity/item/item_entity.hpp"
#include "world/entity/internal.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "world/entity/entity_nbt_helpers.hpp"
#include "tuff/simulation/entity_damage.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/item/item_tags.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace tuff {

ItemEntity::ItemEntity(World &world, Vec3 pos, ItemStack stack)
    : ItemEntity(world, pos, std::move(stack), Vec3{}) {
  setDeltaMovement(initialItemMotion(random_));
}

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
  (void)world;
  entityData_.define(kDataItemId, EntityDataSerializer::ItemStack, ItemStack{});
  entityData_.set(kDataItemId, item);
  setPos(pos);
  setDeltaMovement(motion);
  bobOffs = random_.nextFloat() * static_cast<float>(std::numbers::pi) * 2.0f;
  yaw = random_.nextFloat() * 360.0f;
  oldPosition = position;
}

void ItemEntity::syncDataFields() {
#if TUFF_OPT_ITEM_MERGE_INDEX
  WorldEntitySpatialTraits::syncItem(*this);
#endif
  entityData_.set(kDataItemId, item);
}

void ItemEntity::setFluidMovement(double multiplier) {
  applyItemFluidMovement(deltaMovement, multiplier);
}

bool ItemEntity::isMergable() const {
  return isItemStackMergable(isRemoved(), pickupDelay, age, item.count,
                             item.maxStackSize());
}

namespace {

bool damageSourceMatchesResistanceEntry(const DamageSource &source,
                                        std::string_view rawEntry) {
  const bool isTag = !rawEntry.empty() && rawEntry.front() == '#';
  if (isTag)
    rawEntry.remove_prefix(1);
  constexpr std::string_view kPrefix = "minecraft:";
  if (rawEntry.starts_with(kPrefix))
    rawEntry.remove_prefix(kPrefix.size());

  // Damage type tags (DamageTypeTagsProvider.java).
  if (rawEntry == "is_fire")
    return source.isFire || source.kind == DamageKind::Fire ||
           source.kind == DamageKind::OnFire ||
           source.kind == DamageKind::Lava ||
           source.kind == DamageKind::HotFloor;
  if (rawEntry == "is_explosion")
    return source.isExplosion || source.kind == DamageKind::Explosion;
  if (rawEntry == "is_lightning")
    return source.isLightning || source.kind == DamageKind::LightningBolt;
  if (rawEntry == "is_projectile")
    return source.isProjectile || source.kind == DamageKind::Projectile;
  if (rawEntry == "is_fall")
    return source.isFall || source.kind == DamageKind::Fall ||
           source.kind == DamageKind::EnderPearl;
  if (rawEntry == "is_freezing")
    return source.isFreezing || source.kind == DamageKind::Freeze;
  if (rawEntry == "is_drowning")
    return source.kind == DamageKind::Drown;
  if (rawEntry == "bypasses_armor")
    return source.bypassesArmor;
  if (rawEntry == "bypasses_invulnerability")
    return source.bypassesInvulnerability;
  if (rawEntry == "bypasses_effects")
    return source.bypassesEffects;
  if (rawEntry == "bypasses_resistance")
    return source.bypassesResistance;
  if (rawEntry == "bypasses_enchantments")
    return source.bypassesEnchantments;
  if (rawEntry == "bypasses_cooldown")
    return source.bypassesCooldown;
  if (rawEntry == "no_knockback")
    return source.noKnockback;
  if (rawEntry == "no_impact")
    return source.noImpact;
  if (rawEntry == "damages_helmet")
    return source.damagesHelmet;
  if (rawEntry == "is_player_attack")
    return source.kind == DamageKind::PlayerAttack;
  if (rawEntry == "burn_from_stepping")
    return source.kind == DamageKind::HotFloor;
  if (rawEntry == "always_kills_armor_stands")
    return source.alwaysKillsArmorStands;
  if (rawEntry == "can_break_armor_stand")
    return source.canBreakArmorStand;
  if (rawEntry == "always_hurts_ender_dragons")
    return source.alwaysHurtsEnderDragons;
  if (isTag)
    return false;

  // Explicit DamageType registry IDs (DamageTypes.java / DamageResistant.java:14-24).
  if (rawEntry == "in_fire" || rawEntry == "campfire")
    return source.kind == DamageKind::Fire;
  if (rawEntry == "on_fire")
    return source.kind == DamageKind::OnFire;
  if (rawEntry == "lava")
    return source.kind == DamageKind::Lava;
  if (rawEntry == "hot_floor")
    return source.kind == DamageKind::HotFloor;
  if (rawEntry == "explosion" || rawEntry == "player_explosion" ||
      rawEntry == "bad_respawn_point" || rawEntry == "fireworks")
    return source.isExplosion || source.kind == DamageKind::Explosion;
  if (rawEntry == "lightning_bolt")
    return source.isLightning || source.kind == DamageKind::LightningBolt;
  if (rawEntry == "cactus")
    return source.kind == DamageKind::Cactus;
  if (rawEntry == "sweet_berry_bush")
    return source.kind == DamageKind::SweetBerryBush;
  if (rawEntry == "falling_block")
    return source.kind == DamageKind::FallingBlock;
  if (rawEntry == "falling_anvil")
    return source.kind == DamageKind::Anvil;
  if (rawEntry == "falling_stalactite")
    return source.kind == DamageKind::FallingStalactite;
  if (rawEntry == "arrow" || rawEntry == "trident" ||
      rawEntry == "mob_projectile" || rawEntry == "spit" ||
      rawEntry == "wind_charge" || rawEntry == "fireball" ||
      rawEntry == "unattributed_fireball" || rawEntry == "wither_skull" ||
      rawEntry == "thrown")
    return source.isProjectile || source.kind == DamageKind::Projectile;
  if (rawEntry == "magic" || rawEntry == "indirect_magic" ||
      rawEntry == "dragon_breath" || rawEntry == "sonic_boom")
    return source.kind == DamageKind::Magic;
  if (rawEntry == "fall" || rawEntry == "stalagmite")
    return source.kind == DamageKind::Fall;
  if (rawEntry == "fly_into_wall")
    return source.kind == DamageKind::FlyIntoWall;
  if (rawEntry == "ender_pearl")
    return source.kind == DamageKind::EnderPearl;
  if (rawEntry == "player_attack" || rawEntry == "spear")
    return source.kind == DamageKind::PlayerAttack;
  if (rawEntry == "mob_attack" || rawEntry == "mob_attack_no_aggro" ||
      rawEntry == "sting")
    return source.kind == DamageKind::MobAttack;
  if (rawEntry == "mace_smash")
    return source.kind == DamageKind::MaceSmash;
  if (rawEntry == "cramming")
    return source.kind == DamageKind::Cramming;
  if (rawEntry == "drown" || rawEntry == "dry_out")
    return source.kind == DamageKind::Drown;
  if (rawEntry == "freeze")
    return source.isFreezing || source.kind == DamageKind::Freeze;
  if (rawEntry == "starve")
    return source.kind == DamageKind::Starve;
  if (rawEntry == "in_wall")
    return source.kind == DamageKind::InWall;
  if (rawEntry == "outside_border")
    return source.kind == DamageKind::OutOfBorder;
  if (rawEntry == "out_of_world")
    return source.kind == DamageKind::FellOutOfWorld;
  if (rawEntry == "wither")
    return source.kind == DamageKind::Wither;
  if (rawEntry == "generic")
    return source.kind == DamageKind::Generic;
  if (rawEntry == "generic_kill")
    return source.kind == DamageKind::GenericKill;
  if (rawEntry == "thorns")
    return source.kind == DamageKind::Thorns;
  return false;
}

bool itemStackCanBeHurtBy(const ItemStack &stack, const DamageSource &source) {
  return sim::canDamageItem(stack, [&](std::string_view entry) {
    return damageSourceMatchesResistanceEntry(source, entry);
  });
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
#ifdef TUFF_CARPET
  if (carpet::lightningKillsDropsFix && age <= 8 &&
      source.kind == DamageKind::LightningBolt && source.directEntity &&
      source.directEntity->typeName() == "minecraft:lightning_bolt") {
    // LightningBolt::tick ignites before dispatching the damage.
    if (remainingFireTicks == 8 * 20)
      clearFire();
    return false;
  }
#endif
  // Matches ItemEntity.hurtServer (ItemEntity.java:279-297) and
  // Entity.isInvulnerableToBase (Entity.java:2951-2956).
  if (isRemoved() || item.empty())
    return false;
  if (isInvulnerable() && !source.bypassesInvulnerability &&
      !source.isCreativePlayer) {
    return false;
  }
  if ((source.isFire || source.kind == DamageKind::Fire ||
       source.kind == DamageKind::OnFire || source.kind == DamageKind::Lava ||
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
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action hit(world, this, TP_DAMAGE);
  if (hit) {
    hit.text = source.typePath();
    hit.data = typeName();
    if (!plugin::allowDamage(hit, damage))
      return false;
  }
  const auto healthBefore = health;
#endif
  hurtMarked = true;
  health = sim::itemHealthAfterDamage(health, damage);
#ifdef TUFF_PLUGIN_LOADER
  hit.value = healthBefore - health;
  hit.finish(true);
#endif
  world.gameEvent(GameEventId::EntityDamage, position,
                  GameEventContext::of(source.causingEntity));
  if (health <= 0) {
    sim::spillDestroyedItem(item, [&](const ItemStack &inner) {
#ifdef TUFF_PLUGIN_LOADER
      plugin::spawnFresh(world, std::make_shared<ItemEntity>(world, position, inner),
                         "destroyed_item");
#else
      world.addEntity(std::make_shared<ItemEntity>(world, position, inner));
#endif
    });
    discard();
  }
  return true;
}

bool ItemEntity::ignoreExplosion(World &world, ExplosionInteraction interaction,
                                 const Entity *indirectSource) const {
  // Matches ItemEntity.ignoreExplosion (ItemEntity.java:299-302) and
  // ServerExplosion.shouldAffectBlocklikeEntities (ServerExplosion.java:306-311):
  // wind bursts (ExplosionInteraction::Trigger) never push items, and when
  // mobGriefing is disabled non-destructive interactions (None / Mob) also
  // ignore items.
  if (interaction == ExplosionInteraction::Trigger)
    return true;
  if (indirectSource != nullptr &&
      (indirectSource->typeName() == "minecraft:wind_charge" ||
       indirectSource->typeName() == "minecraft:breeze_wind_charge")) {
    return true;
  }
  const bool affectsBlocklike = interaction == ExplosionInteraction::Block ||
                                interaction == ExplosionInteraction::Tnt;
  if (!world.rules.mobGriefing && !affectsBlocklike) {
    return true;
  }
  return Entity::ignoreExplosion(world);
}

void ItemEntity::tryToMerge(World &world, ItemEntity &other) {
  (void)world;
  const int limit = other.item.maxStackSize();
  if (!isItemStackMergable(other.isRemoved(), other.pickupDelay, other.age,
                           other.item.count, limit))
    return;
  const auto target = mergeItemStacks(
      ItemMergeView{item, pickupDelay, age},
      ItemMergeView{other.item, other.pickupDelay, other.age},
      owner == other.owner, limit);
  if (target == MergeTarget::None)
    return;
  auto &to = target == MergeTarget::First ? *this : other;
  auto &from = target == MergeTarget::First ? other : *this;
  to.syncDataFields();
  if (from.item.count <= 0)
    from.discard();
  else
    from.syncDataFields();
}

void ItemEntity::mergeWithNeighbours(World &world) {
  if (!isMergable())
    return;
  auto box = boundingBox().inflate(0.5, 0.0, 0.5);
  world.entitySectionManager().visitItemMergeCandidates(
      *this, box, [](ItemEntity &source, ItemEntity &other, World &level) {
        source.tryToMerge(level, other);
        return !source.isRemoved();
      });
}

void ItemEntity::notifyPickup(World &world, LivingEntity &collector) const {
  if (!thrower)
    return;
  auto source = world.entitySectionManager().findByUuid(*thrower);
  if (!source && world.observers().findEntityInOtherDimensions)
    source = world.observers().findEntityInOtherDimensions(*thrower);
  if (!source || source->isRemoved())
    return;
  // LivingEntity.onItemPickup runs before ServerPlayer.onItemPickup.
  if (auto *player = dynamic_cast<ServerPlayer *>(source.get());
      player && player->onThrownItemPickedUpByEntity)
    player->onThrownItemPickedUpByEntity(item, collector);
  if (auto *player = dynamic_cast<ServerPlayer *>(&collector);
      player && player->onThrownItemPickedUpByPlayer)
    player->onThrownItemPickedUpByPlayer(item, *source);
}

void ItemEntity::playerTouch(World &world, ServerPlayer &player) {
  if (isRemoved() || pickupDelay != 0 || item.empty())
    return;
  if (owner.has_value() && *owner != player.uuid)
    return;
  const int originalCount = item.count;
#ifdef TUFF_PLUGIN_LOADER
  plugin::Action pickup(world, &player, TP_PICKUP);
  if (pickup) {
    pickup.pos = blockPosition();
    pickup.text = item.id();
    pickup.data = player.typeName();
    pickup.value = originalCount;
    if (!pickup.allow())
      return;
  }
#endif
  int accepted = originalCount;
  if (player.onItemPickup)
    accepted = std::clamp(player.onItemPickup(item), 0, originalCount);
#ifdef TUFF_PLUGIN_LOADER
  // AFTER carries the accepted count and the remaining stack size.
  pickup.value = accepted;
  pickup.flags = static_cast<uint32_t>(originalCount - accepted);
#endif
  if (accepted <= 0) {
#ifdef TUFF_PLUGIN_LOADER
    pickup.finish(false);
#endif
    return;
  }
  // Inventory.add loops until no progress. A survival partial insertion
  // changes the stack, but the final failed iteration returns false.
  if (accepted < originalCount) {
    item.count -= accepted;
    syncDataFields();
#ifdef TUFF_PLUGIN_LOADER
    pickup.finish(true);
#endif
    return;
  }
  if (world.observers().entityTakenObserver)
    world.observers().entityTakenObserver(player.id, id, originalCount);
  // Java restores the original count on the discarded stack before criteria.
  discard();
  if (player.onItemCollected)
    player.onItemCollected(item, originalCount);
  notifyPickup(world, player);
#ifdef TUFF_PLUGIN_LOADER
  pickup.finish(true);
#endif
}

void ItemEntity::tick(World &world) {
  struct WorldItemEntityHooks {
    World &world;
    ItemEntity &self;

    bool isItemEmpty() const { return self.item.empty(); }
    void discard() { self.discard(); }
    void baseTick() { self.baseTick(world); }
    bool isRemoved() const { return self.isRemoved(); }
    int &pickupDelay() { return self.pickupDelay; }
    Vec3 captureOldPosition() {
      self.oldPosition = self.position;
      return self.oldPosition;
    }
    FluidDepths fluidDepths() const {
      return {self.fluidHeight(world, false), self.fluidHeight(world, true)};
    }
    bool isNoGravity() const { return self.isNoGravity(); }
    Vec3 &deltaMovement() { return self.deltaMovement; }
    bool refreshNoPhysics() {
      self.noPhysics = !world.noCollision(&self, self.boundingBox().deflate(1.0e-7));
      return self.noPhysics;
    }
    void pushOutOfBlocks() {
      const Aabb box = self.boundingBox();
      self.moveTowardsClosestSpace(world, self.position.x,
                                   (box.minY + box.maxY) / 2.0,
                                   self.position.z);
    }
    bool isOnGround() const { return self.onGround; }
    int tickCount() const { return self.tickCount; }
    int entityId() const { return self.id; }
    void applyEffectsFromBlocksForLastMovements() {
      self.applyEffectsFromBlocksForLastMovements(world);
    }
    void move(const Vec3 &movement) { self.move(world, movement); }
    Vec3 position() const { return self.position; }
    void onPositionMoved(const Vec3 &pos) {
      world.wakeHopperItemWatchers(pos);
    }
    void applyEffectsFromBlocks() { self.applyEffectsFromBlocks(world); }
    double groundFriction() const {
      return blockMetadata(
                 world.getBlock(self.getBlockPosBelowThatAffectsMyMovement(world)))
          .friction;
    }
    bool isMergable() const { return self.isMergable(); }
    void mergeWithNeighbours() { self.mergeWithNeighbours(world); }
    int &age() { return self.age; }
    void updateFluidInteraction() { self.updateFluidInteraction(world); }
  };
  static_assert(ItemEntityStepHooks<WorldItemEntityHooks>);
  stepItemEntity(WorldItemEntityHooks{world, *this});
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
