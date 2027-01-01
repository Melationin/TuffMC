#include "tuff/core/nbt.hpp"
#include "tuff/world/block/block.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectiles.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/item/potion_registry.hpp"
#include "tuff/world/level/gameevent/game_event.hpp"
#include "tuff/world/level/world.hpp"
#include "tuff/world/level/world_observers.hpp"

#include <cassert>
#include <cmath>
#include <memory>
#include <vector>

namespace {
using namespace tuff;

void testWaterImpact() {
  World world;
  world.loadChunk(0, 0);
  const Pos base{6, 64, 6};
  const Pos fire = base.relative(Direction::Up);
  world.setBlock(base, Blocks::STONE.defaultState(), 3);
  world.setBlock(fire, Blocks::FIRE.defaultState(), 3);
  assert(world.getBlock(fire).is(Blocks::FIRE));
  auto bottle = std::make_shared<ThrownPotion>(
      makePotionStack("minecraft:splash_potion", "water", 1));
  bottle->setPos(6.5, 66.5, 6.5);
  bottle->setDeltaMovement(0, -2, 0);
  world.addEntity(bottle);
  std::vector<GameEventId> events;
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3 pos, const GameEventContext &ctx) {
        if (id != GameEventId::BlockDestroy && id != GameEventId::ProjectileLand)
          return;
        events.push_back(id);
        assert(ctx.sourceEntity == bottle.get() && !bottle->isRemoved());
        assert(ctx.affectedState && pos.x == 6.5 && pos.z == 6.5);
        if (id == GameEventId::BlockDestroy) {
          assert(pos.y == 65.5 && ctx.affectedState->is(Blocks::FIRE));
          assert(gameEventFrequency(id) == 12 && world.getBlock(fire).isAir());
        } else {
          assert(pos.y == 64.5 && ctx.affectedState->is(Blocks::STONE));
        }
      };
  bottle->tick(world);
  assert(bottle->isRemoved());
  assert((events == std::vector{GameEventId::BlockDestroy, GameEventId::ProjectileLand}));
}

ItemStack starredRocket() {
  FireworksData fireworks;
  fireworks.explosions.emplace_back();
  return withItemFireworks(itemStack(Items::FIREWORK_ROCKET, 1), fireworks);
}

void testImpactOrder() {
  World world;
  world.loadChunk(0, 0);
  const Pos target{6, 64, 6};
  world.setBlock(target, Blocks::TARGET.defaultState(), 3);
  auto rocket = std::make_shared<FireworkRocketEntity>(
      world, Vec3{4.5, 64.5, 6.5}, starredRocket(), nullptr, true);
  rocket->setDeltaMovement(2, 0, 0);
  world.addEntity(rocket);
  std::vector<GameEventId> events;
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3 pos, const GameEventContext &ctx) {
        if (id == GameEventId::Explode) {
          assert(world.getBlock(target).getView("power") == "0");
          assert(pos.x == rocket->position.x && !rocket->isRemoved());
        } else if (id == GameEventId::ProjectileLand) {
          assert(ctx.sourceEntity == rocket.get() && rocket->isRemoved());
          assert(pos.x == 6.5 && pos.y == 64.5 && pos.z == 6.5);
          assert(ctx.affectedState && ctx.affectedState->getView("power") == "15");
        } else {
          return;
        }
        events.push_back(id);
      };
  rocket->tick(world);
  assert((events == std::vector{GameEventId::Explode, GameEventId::ProjectileLand}));

  // An entity hit explodes even without stars. LAND uses the hit point.
  events.clear();
  FireworkRocketEntity contact(world, Vec3{3.5, 65.5, 3.5},
                               itemStack(Items::FIREWORK_ROCKET, 1));
  ServerPlayer victim(world, Vec3{4, 65, 3.5});
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3 pos, const GameEventContext &ctx) {
        if (id == GameEventId::Explode) {
          assert(pos.x == 3.5);
        } else if (id == GameEventId::ProjectileLand) {
          assert(pos.x == 3.75 && ctx.sourceEntity == &contact);
          assert(!ctx.affectedState && contact.isRemoved());
        } else {
          return;
        }
        events.push_back(id);
      };
  contact.hitTargetOrDeflectSelf(world, EntityHitResult{&victim, {3.75, 65.5, 3.5}});
  assert((events == std::vector{GameEventId::Explode, GameEventId::ProjectileLand}));

  // LargeFireball.explode belongs to onHit *after* super.onHit.
  events.clear();
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3, const GameEventContext &) {
        if (id == GameEventId::Explode || id == GameEventId::ProjectileLand)
          events.push_back(id);
      };
  LargeFireball ball;
  ball.setPos(6.5, 65.0, 6.5);
  ball.hitTargetOrDeflectSelf(world, BlockHitResult{true, target, Direction::Up,
                                                   {6.5, 65.0, 6.5}});
  assert((events == std::vector{GameEventId::ProjectileLand, GameEventId::Explode}));

  // Explicit entityInside, even for a rocket without stars.
  world.observers().gameEventObserver = {};
  world.setBlock(target, Blocks::COBWEB.defaultState(), 3);
  FireworkRocketEntity plain(world, Vec3{6.5, 65.0, 6.5},
                             itemStack(Items::FIREWORK_ROCKET, 1));
  plain.fallDistance = 4.0;
  plain.hitTargetOrDeflectSelf(world, BlockHitResult{true, target, Direction::Up,
                                                    {6.5, 65.0, 6.5}});
  assert(!plain.isRemoved() && plain.fallDistance == 0.0);
}

void testGlidingHands() {
  World world;
  world.loadChunk(0, 0);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{6.25, 90, 6.5});
  world.addEntity(player);
  player->onGround = false;
  player->yaw = player->pitch = 0;
  player->setItemSlot(EquipmentSlot::Chest, itemStack(Items::ELYTRA, 1));
  assert(player->tryToStartFallFlying(world));
  player->entityData().set(ServerPlayer::kDataPlayerMainHandId, 1);
  auto stack = itemStack(Items::FIREWORK_ROCKET, 2);
  player->setItemSlot(EquipmentSlot::MainHand, stack);
  ItemUseParams use;
  use.player = player.get();
  use.eyePos = player->eyePosition();
  assert(useItemInAir(world, stack, use).outcome == InteractionOutcome::Success);
  auto rocket = std::dynamic_pointer_cast<FireworkRocketEntity>(world.entities.back());
  assert(rocket && rocket->position.x == player->position.x);
  auto check = [&](double dx, double dz) {
    rocket->tick(world);
    assert(!rocket->isRemoved());
    assert(std::abs(rocket->position.x - player->position.x - dx) < 0.0001);
    assert(std::abs(rocket->position.z - player->position.z - dz) < 0.0001);
    assert(rocket->position.y == player->position.y);
  };
  check(-0.492404, 0.086824);
  player->setItemSlot(EquipmentSlot::OffHand, stack);
  check(-0.492404, 0.086824);
  player->setItemSlot(EquipmentSlot::MainHand, {});
  check(0.492404, 0.086824);
  player->entityData().set(ServerPlayer::kDataPlayerMainHandId, 0);
  check(-0.492404, 0.086824);
  player->yaw = 90;
  check(-0.086824, -0.492404);
  player->stopFallFlying(world);
  check(0, 0);
}

void testGlidingWallImpact() {
  World world;
  world.loadChunk(0, 0);
  world.setBlock({5, 90, 7}, Blocks::STONE.defaultState(), 3);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{6.25, 90.25, 6.5});
  world.addEntity(player);
  player->onGround = false;
  player->yaw = player->pitch = 0;
  player->setItemSlot(EquipmentSlot::Chest, itemStack(Items::ELYTRA, 1));
  assert(player->tryToStartFallFlying(world));
  player->entityData().set(ServerPlayer::kDataPlayerMainHandId, 1);
  player->setItemSlot(EquipmentSlot::MainHand, starredRocket());
  auto rocket = std::make_shared<FireworkRocketEntity>(world, starredRocket(), *player);
  world.addEntity(rocket);
  bool exploded = false;
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3 pos, const GameEventContext &ctx) {
        if (id == GameEventId::Explode) {
          assert(ctx.sourceEntity == player.get());
          assert(std::abs(pos.x - 5.757596) < 0.0001);
          assert(std::abs(pos.z - 6.586824) < 0.0001);
          exploded = true;
        }
      };
  rocket->tick(world);
  assert(exploded && rocket->isRemoved());
}

void testLoyaltyPlayerTouch() {
  World world;
  world.loadChunk(0, 0);
  auto owner = std::make_shared<ServerPlayer>(world, Vec3{5.5, 64, 5.5});
  owner->creative = false;
  world.addEntity(owner);
  int items = 0;
  owner->onItemPickup = [&](const ItemStack &stack) {
    assert(stack.is(Items::TRIDENT));
    items += stack.count;
    return stack.count;
  };
  auto trident = std::make_shared<ThrownTrident>();
  trident->setOwner(owner.get());
  trident->setPos(owner->eyePosition() + Vec3{0, 1.25, 0});
  trident->pickup = AbstractArrow::Pickup::Allowed;
  trident->loyalty = 1;
  trident->setInGround(true);
  trident->setDealtDamage(true);
  trident->shakeTime = 2;
  world.addEntity(trident);
  trident->tick(world);
  assert(trident->isInGround() && trident->noPhysics && trident->shakeTime == 1);
  owner->touchNearbyEntities(world);
  assert(!trident->isRemoved() && items == 0);
  trident->tick(world);
  assert(trident->shakeTime == 0);
  assert(!owner->boundingBox().inflate(1.0, 0.5, 1.0).intersects(trident->boundingBox()));
  owner->touchNearbyEntities(world);
  assert(!trident->isRemoved() && items == 0);
  trident->setPos(owner->eyePosition());
  trident->setDeltaMovement(0, 0, 0);
  trident->tick(world);
  assert(!trident->isRemoved() && trident->deltaMovement.lengthSqr() == 0);
  owner->touchNearbyEntities(world);
  assert(trident->isRemoved() && items == 1);
}

void testUnresolvedTridentOwner() {
  World world;
  world.loadChunk(0, 0);
  auto owner = std::make_shared<ServerPlayer>(world, Vec3{1, 64, 1}, "owner");
  auto other = std::make_shared<ServerPlayer>(world, Vec3{6, 64, 6}, "other");
  world.addEntity(owner);
  world.addEntity(other);
  other->creative = false;
  int items = 0;
  other->onItemPickup = [&](const ItemStack &stack) {
    assert(stack.is(Items::TRIDENT));
    items += stack.count;
    return stack.count;
  };
  ThrownTrident original;
  original.setOwner(owner.get());
  original.setInGround(true);
  original.pickup = AbstractArrow::Pickup::Allowed;
  original.setPickupItemStack(itemStack(Items::TRIDENT, 1));
  original.playerTouch(world, *other);
  assert(!original.isRemoved() && items == 0);
  owner->discard();
  nbt::Tag saved = nbt::Tag::makeCompound();
  original.addAdditionalSaveData(saved);
  ThrownTrident loaded;
  loaded.readAdditionalSaveData(saved);
  assert(loaded.ownerUuid() == owner->uuid && !loaded.getOwner(world));
  loaded.shakeTime = 1;
  loaded.playerTouch(world, *other);
  assert(!loaded.isRemoved() && items == 0);
  loaded.shakeTime = 0;
  loaded.pickup = AbstractArrow::Pickup::Disallowed;
  loaded.playerTouch(world, *other);
  assert(!loaded.isRemoved() && items == 0);
  loaded.pickup = AbstractArrow::Pickup::Allowed;
  loaded.playerTouch(world, *other);
  assert(loaded.isRemoved() && items == 1);
}

struct RejectHit final : LivingEntity {
  RejectHit() : LivingEntity("minecraft:villager") {}
  int hits = 0;
  bool explicitEffects = false;
  bool rememberedAtDamage = false;
  bool hurtServer(World &, const DamageSource &source, float) override {
    if (source.kind == DamageKind::Projectile) {
      ++hits;
      explicitEffects = source.handlesPostAttackEffects;
      auto *owner = dynamic_cast<LivingEntity *>(source.causingEntity);
      rememberedAtDamage = owner && owner->lastHurtMob().get() == this;
    }
    return false;
  }
};

void testRejectedHitAndPostAttackOwnership() {
  World world;
  world.loadChunk(0, 0);
  auto owner = std::make_shared<ServerPlayer>(world, Vec3{1, 64, 1});
  world.addEntity(owner);
  auto target = std::make_shared<RejectHit>();
  target->setPos(6, 64, 6);
  world.addEntity(target);
  const EntityHitResult hit{target.get(), {5.7, 65, 6}};
  Arrow arrow;
  arrow.setOwner(owner.get());
  arrow.setDeltaMovement(1, 0, 0);
  arrow.hitTargetOrDeflectSelf(world, hit);
  assert(target->hits == 1 && target->rememberedAtDamage && !target->explicitEffects);
  assert(owner->lastHurtMob() == target && arrow.deltaMovement.x < 0);
  LlamaSpitEntity spit;
  spit.setOwner(owner.get());
  spit.hitTargetOrDeflectSelf(world, hit);
  assert(target->hits == 2 && target->explicitEffects);

  auto next = std::make_shared<RejectHit>();
  next->setPos(10, 64, 10);
  world.addEntity(next);
  WindCharge charge;
  charge.setOwner(owner.get());
  charge.setPos(9.7, 65, 10);
  bool sawLand = false;
  world.observers().gameEventObserver =
      [&](GameEventId id, Vec3 pos, const GameEventContext &ctx) {
        if (id == GameEventId::ProjectileLand) {
          assert(!charge.isRemoved() && ctx.sourceEntity == &charge);
          assert(!ctx.affectedState && pos.x == 9.7);
          sawLand = true;
        }
      };
  charge.hitTargetOrDeflectSelf(world, EntityHitResult{next.get(), charge.position});
  assert(sawLand && charge.isRemoved());
  assert(next->hits == 1 && next->explicitEffects && next->rememberedAtDamage);
}

void testSinglePostAttack() {
  for (bool wind : {false, true}) {
    World world;
    world.loadChunk(0, 0);
    auto owner = std::make_shared<ServerPlayer>(world, Vec3{1, 64, 1});
    owner->creative = false;
    world.addEntity(owner);
    auto target = std::make_shared<LivingEntity>("minecraft:villager");
    target->setPos(6, 64, 6);
    world.addEntity(target);
    // Guaranteed proc, outside armor slots so normal armor wear cannot mask a double call.
    target->setItemSlot(EquipmentSlot::OffHand, withItemEnchantment(
        itemStack("minecraft:diamond_sword", 1), "minecraft:thorns", 10));
    auto hit = [&](auto &projectile) {
      projectile.setOwner(owner.get());
      projectile.setPos(5.7, 65, 6);
      projectile.hitTargetOrDeflectSelf(world, EntityHitResult{target.get(), projectile.position});
    };
    if (wind) {
      WindCharge charge;
      hit(charge);
    } else {
      LlamaSpitEntity spit;
      hit(spit);
    }
    assert(target->getItemBySlot(EquipmentSlot::OffHand).damageValue() == 2);
  }
}
} // namespace

int main() {
  testWaterImpact();
  testImpactOrder();
  testGlidingHands();
  testGlidingWallImpact();
  testLoyaltyPlayerTouch();
  testUnresolvedTridentOwner();
  testRejectedHitAndPostAttackOwnership();
  testSinglePostAttack();
}
