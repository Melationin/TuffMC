#include "tuff/world/level/world.hpp"
#include "tuff/world/chunk/data_fixer.hpp"
#include "tuff/world/entity/entity_codec.hpp"
#include "tuff/world/entity/entity_section_manager.hpp"
#include "tuff/world/block/entity/containers.hpp"
#include "tuff/world/block/entity/piston.hpp"
#include "tuff/world/entity/entity.hpp"
#include "tuff/world/entity/living_entity.hpp"
#include "tuff/world/entity/mob.hpp"
#include "tuff/world/entity/mob/flying_and_witch.hpp"
#include "tuff/world/entity/mob/happy_ghast.hpp"
#include "tuff/world/entity/mob/monster.hpp"
#include "tuff/world/entity/mob/overworld_monsters.hpp"
#include "tuff/world/entity/mob/villager.hpp"
#include "tuff/world/entity/mob/slime.hpp"
#include "tuff/world/entity/mob/illagers.hpp"
#include "tuff/world/entity/player.hpp"
#include "tuff/world/entity/projectile/projectile.hpp"
#include "tuff/world/entity/vehicles.hpp"
#include "tuff/world/item/item_use.hpp"
#include "tuff/world/level/end_dragon_fight.hpp"
#include "tuff/world/level/player_data_storage.hpp"
#include "tuff/world/level/world_border.hpp"
#include "tuff/world/level/world_diagnostics.hpp"
#include "tuff/world/level/world_observers.hpp"
#include "tuff/world/loot/loot_table_registry.hpp"
#include "tuff/world/scores/scoreboard.hpp"

#include <cassert>
#include <cmath>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace tuff;

class StepProbeEntity final : public Entity {
public:
  explicit StepProbeEntity(const char *type = "minecraft:player") : Entity(type) {}
  float stepHeight = 0.6f;
  bool solidCollider = false;
  bool blockOnTick = false;

  float maxUpStep() const override { return stepHeight; }
  bool canBeCollidedWith() const override { return solidCollider; }
  EntityDimensions getDimensions(Pose p) const override {
    if (p == Pose::Crouching)
      return EntityDimensions::scalable(0.6f, 1.5f).withEyeHeight(1.27f);
    return Entity::getDimensions(p);
  }
  void tick(World &world) override { (void)world; }
};

void testOrbFireDamageAndSpawn() {
  World world;
  world.loadChunk(0, 0);
  world.setBlock({4, 64, 4}, defaultState("stone"), 0);
  const Vec3 embedded{5.125, 64.25, 4.5};
  const auto before = world.random.rawState();
  ExperienceOrb orb(world, embedded, 7);
  // The nearest free center is on the expanded face, not the search limit.
  assert(orb.position.x == 5.25 && orb.position.y == embedded.y &&
         orb.position.z == embedded.z && orb.xpValue == 7);
  assert(world.noCollision(nullptr, orb.boundingBox()));

  ExperienceOrb directed(world, {5.375, 64.25, 4.5}, {-1, 0, 0}, 3);
  assert(directed.position.x == 5.25 && directed.deltaMovement.x <= 0);
  ExperienceOrb tiny(world, {7.5, 64.25, 4.5}, {0.000005, 0, 0}, 1);
  assert(tiny.position.x == 7.5 && tiny.deltaMovement.x >= 0);
  ExperienceOrb trapped(world, {4.5, 64.25, 4.5}, 1);
  assert(trapped.position.x == 4.5 && trapped.position.y == 64.25 &&
         trapped.position.z == 4.5);
  auto summoned = std::dynamic_pointer_cast<ExperienceOrb>(
      createEntityById(world, "minecraft:experience_orb", embedded));
  assert(summoned && summoned->position.x == embedded.x &&
         summoned->xpValue == 0 && summoned->deltaMovement.lengthSqr() == 0);
  assert(world.random.rawState() == before);

  world.setBlock({8, 64, 4}, defaultState("stone_slab").with("type", "bottom"), 0);
  ExperienceOrb slab(world, {8.5, 64.375, 4.5}, 1);
  assert(slab.position.y == 64.5);
  // Equal X/Z escapes. The first merged Z strip extends along X.
  ExperienceOrb corner(world, {5.125, 64.25, 5.125}, 1);
  assert(corner.position.x == 5.125 && corner.position.z == 5.25);

  ExperienceOrb::award(world, embedded, 7);
  const auto spawned = world.entitiesIn({4, 64, 4, 6, 65, 5});
  assert(spawned.size() == 1);
  auto *awarded = dynamic_cast<ExperienceOrb *>(spawned.at(0));
  assert(awarded && awarded->position.x == 5.25 && awarded->xpValue == 7);

  Entity &base = orb;
  const bool burned = base.hurtServer(
      world, DamageSource::fromKind(DamageKind::Lava), 4.0f);
  assert(burned && orb.health == 1 && orb.hurtMarked && !orb.isRemoved());
  const bool killed = base.hurt(world, DamageKind::OnFire, 1.0f);
  assert(killed && orb.isRemoved() && orb.health == 0);
  assert(!base.hurt(world, DamageKind::Fire, 1.0f));
  trapped.setInvulnerable(true);
  assert(!trapped.hurt(world, DamageKind::Fire, 1.0f));
  assert(!trapped.hurtMarked && trapped.health == 5);
  auto source = DamageSource::fromKind(DamageKind::Fire);
  source.bypassesInvulnerability = true;
  const bool bypassed = trapped.hurtServer(world, source, 0.25f);
  assert(bypassed && trapped.health == 4 && trapped.hurtMarked);
  const bool fire = slab.hurt(world, DamageKind::Fire, 0.5f);
  assert(fire && slab.health == 4);
}

void testEntityTypeRegistry() {
  const auto &all = entityRegistry();
  assert(all.size() == 157);
  std::set<int> protocolIds;
  for (const auto &entry : all) {
    assert(entry.protocolId >= 0 && entry.protocolId < 157);
    assert(protocolIds.insert(entry.protocolId).second);
    assert(entityTypeByProtocolId(entry.protocolId) == &entry);
    assert(entityType(entry.name) == &entry);
  }
  const auto *player = entityType("minecraft:player");
  assert(player && player->protocolId == 155);
  assert(player->eyeHeight > 1.5 && player->height > 1.7);
  const auto *tnt = entityType("minecraft:tnt");
  assert(tnt && tnt->simulated && tnt->protocolId == 132);
  const auto *boat = entityType("minecraft:oak_boat");
  assert(boat && boat->width > 1.3f && boat->height > 0.5f);
}

void testSynchedEntityDataAndPose() {
  StepProbeEntity probe;
  assert(probe.pose() == Pose::Standing);
  assert(std::abs(probe.dimensions().height - 1.8f) < 1e-4f);

  const std::uint64_t r0 = probe.entityData().revision();
  probe.setCustomName(std::string("Alice"));
  probe.setPose(Pose::Crouching);
  probe.refreshDimensions();
  assert(probe.dimensions().height < 1.6f);

  const auto dirtyS0 = probe.entityData().dirtySince(r0);
  assert(dirtyS0.size() == 2);
  const auto nonDefault = probe.entityData().getNonDefaultValues();
  assert(nonDefault.size() == 2);

  const auto packed = probe.entityData().packDirty();
  assert(packed.size() == 2);
  assert(probe.entityData().packDirty().empty());
  // dirtySince continues to serve independent sessions even after packDirty().
  assert(probe.entityData().dirtySince(r0).size() == 2);
}

void testStepUpSupportAndEntityCollisions() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);
  // Half slab step at x = 6, z = 4, y = 64 (height 0.5).
  BlockState slab = defaultState("stone_slab").with("type", "bottom");
  world.setBlock({6, 64, 4}, slab, 0);

  auto walker = std::make_shared<StepProbeEntity>();
  walker->stepHeight = 0.6f;
  walker->setPos(5.2, 64.0, 4.5);
  world.addEntity(walker);

  walker->move(world, MoverType::Self, {0.0, -0.08, 0.0});
  assert(walker->onGround);
  walker->move(world, MoverType::Self, {1.0, -0.08, 0.0});
  assert(std::abs(walker->position.y - 64.5) < 1e-4);
  assert(walker->position.x > 5.9);
  assert(walker->onGround);
  assert(walker->mainSupportingBlockPos.has_value());
  assert(*walker->mainSupportingBlockPos == (Pos{6, 64, 4}));

  // Same setup with maxUpStep == 0 fails to climb the slab.
  auto nonStepper = std::make_shared<StepProbeEntity>();
  nonStepper->stepHeight = 0.0f;
  nonStepper->setPos(5.2, 64.0, 8.5);
  world.setBlock({6, 64, 8}, slab, 0);
  world.addEntity(nonStepper);
  nonStepper->move(world, MoverType::Self, {0.0, -0.08, 0.0});
  nonStepper->move(world, MoverType::Self, {1.0, 0.0, 0.0});
  assert(std::abs(nonStepper->position.y - 64.0) < 1e-4);
  assert(nonStepper->horizontalCollision);

  // Solid entity collision blocks World::move / getEntityCollisions.
  auto blocker = std::make_shared<StepProbeEntity>();
  blocker->solidCollider = true;
  blocker->setPos(10.0, 64.0, 4.5);
  world.addEntity(blocker);

  auto mover = std::make_shared<StepProbeEntity>();
  mover->stepHeight = 0.0f;
  mover->setPos(9.0, 64.0, 4.5);
  world.addEntity(mover);
  assert(!world.getEntityCollisions(mover.get(),
                                    mover->boundingBox().move(1.0, 0.0, 0.0))
              .empty());
  mover->move(world, MoverType::Self, {2.0, 0.0, 0.0});
  assert(mover->position.x < 9.5);
  assert(mover->horizontalCollision);
}

void testFluidInteraction() {
  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);

  // Create a 3-block flowing water stream along +X.
  world.setBlock({4, 64, 4}, defaultState("water"), 0);
  world.setBlock({5, 64, 4}, defaultState("water").with("level", "1"), 0);
  world.setBlock({6, 64, 4}, defaultState("water").with("level", "2"), 0);

  auto swimmer = std::make_shared<StepProbeEntity>();
  swimmer->setPos(5.5, 64.0, 4.5);
  world.addEntity(swimmer);

  assert(swimmer->updateFluidInteraction(world));
  assert(swimmer->isInWater());
  assert(swimmer->fluidHeight(false) > 0.5);
  assert(swimmer->deltaMovement.x > 0.0);
  assert(!swimmer->isEyeInWater());

  // Submerged 2 blocks deep -> eyes in water.
  world.setBlock({8, 64, 8}, defaultState("water"), 0);
  world.setBlock({8, 65, 8}, defaultState("water"), 0);
  world.setBlock({8, 66, 8}, defaultState("water"), 0);
  swimmer->setPos(8.5, 64.0, 8.5);
  assert(swimmer->updateFluidInteraction(world));
  assert(swimmer->isEyeInWater());
}

void testSweptInsideBlockEffects() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  for (int x = 0; x < 24; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);

  // Place fire at x=4 and water at x=8; move from x=2.5 to x=10.5 in one step.
  world.setBlock({4, 64, 4}, defaultState("fire"), 0);
  world.setBlock({8, 64, 4}, defaultState("water"), 0);
  auto probe = std::make_shared<StepProbeEntity>();
  probe->setPos(2.5, 64.0, 4.5);
  world.addEntity(probe);

  // Fire ignite swept-only test: pass through x=4 without hitting x=8.
  probe->applyEffectsFromBlocks(world, {2.5, 64.0, 4.5}, {6.5, 64.0, 4.5});
  assert(probe->remainingFireTicks > 0);

  // Full sweep from x=2.5 to x=10.5 hits fire at 4, then water at 8 -> extinguished!
  probe->remainingFireTicks = 0;
  probe->applyEffectsFromBlocks(world, {2.5, 64.0, 4.5}, {10.5, 64.0, 4.5});
  assert(probe->remainingFireTicks <= 0);

  // Powder snow freezes and extinguishes; cobweb applies stuck slowdown.
  world.setBlock({12, 64, 4}, defaultState("powder_snow"), 0);
  probe->igniteForTicks(40);
  probe->applyEffectsFromBlocks(world, {10.5, 64.0, 4.5}, {13.5, 64.0, 4.5});
  assert(probe->remainingFireTicks <= 0);
  assert(probe->isInPowderSnow);
  assert(probe->ticksFrozen() > 0);
}

void testPassengerVehicleAttachments() {
  World world;
  world.loadChunk(0, 0);
  world.spawnMinecart({3.5, 64.0625, 4.5});
  auto cart = world.entities.back();
  auto bogged = std::make_shared<Bogged>();
  bogged->setPos(cart->position);
  world.addEntity(bogged);
  assert(bogged->startRiding(*cart, true, false));
  // EntityType.MINECART passengerAttachments + EntityType.BOGGED ridingOffset.
  // Reposition twice to catch cumulative offsets and preserve float widening.
  for (double scale : {1.0, 1.5}) {
    bogged->attributes().setBaseValue(AttributeId::Scale, scale);
    cart->positionRider(*bogged);
    cart->positionRider(*bogged);
    const double expected = cart->position.y + 0.1875f - double(0.7f) * scale;
    assert(std::abs(bogged->position.y - expected) < 1e-12);
    assert(bogged->position.x == cart->position.x);
    assert(bogged->position.z == cart->position.z);
  }

  auto check = [&](const Entity &rider, double y) {
    const Vec3 offset = rider.getVehicleAttachmentPoint(*cart);
    assert(offset.x == 0.0 && offset.z == 0.0);
    assert(std::abs(offset.y - y) < 1e-12);
  };
  check(StepProbeEntity("minecraft:villager"), 0.0);
  check(StepProbeEntity("minecraft:allay"), -0.04f);
  check(StepProbeEntity("minecraft:evoker"), 0.6f);
  check(StepProbeEntity("minecraft:giant"), 3.75);
  check(StepProbeEntity("minecraft:wither_skeleton"), 0.875);
  StepProbeEntity avatar("minecraft:player");
  check(avatar, 0.6);
  avatar.setPose(Pose::Crouching);
  check(avatar, 0.6);
  avatar.setPose(Pose::Swimming);
  check(avatar, 0.0);

  Zombie zombie("minecraft:zombie");
  zombie.setBaby(true);
  check(zombie, 0.1875);
  ZombieVillager villager;
  villager.setBaby(true);
  check(villager, 0.125);
  Phantom phantom;
  phantom.setPhantomSize(2);
  check(phantom, 0.125 * (1.0f + 0.15f * 2));
  HappyGhast ghast;
  ghast.attributes().setBaseValue(AttributeId::Scale, 2.0);
  check(ghast, -0.5);
  ghast.setBaby(true);
  check(ghast, -0.5 * 0.2375f);

  Spider spider;
  CaveSpider cave;
  check(spider, 0.3125);
  check(cave, 0.0);
  assert(cave.getVehicleAttachmentPoint(avatar).y == 0.21875);
  StepProbeEntity sameWidth("minecraft:spider");
  assert(spider.getVehicleAttachmentPoint(sameWidth).y == 0.3125);
  StepProbeEntity wide("minecraft:ghast");
  assert(spider.getVehicleAttachmentPoint(wide).y == 0.0);
}

void testRidingAndVehicleTree() {
  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);
  for (int x = 2; x <= 10; ++x)
    world.setBlock({x, 64, 4}, defaultState("rail").with("shape", "east_west"), 0);

  world.spawnMinecart({3.5, 64.0625, 4.5});
  auto cart = world.entities.back();
  auto rider = std::make_shared<StepProbeEntity>();
  rider->setPos(3.5, 64.0, 4.5);
  world.addEntity(rider);

  // Cannot ride oneself or form a cycle.
  assert(!rider->startRiding(*rider, true, false));
  assert(rider->startRiding(*cart, true, false));
  assert(!cart->startRiding(*rider, true, false));
  assert(rider->isPassenger());
  assert(cart->isVehicle());
  assert(rider->getVehicle().get() == cart.get());
  assert(&rider->getRootVehicle() == cart.get());

  // Moving the cart and ticking the world moves the passenger too.
  cart->setDeltaMovement(0.3, 0.0, 0.0);
  const double startX = cart->position.x;
  world.tick();
  assert(cart->position.x > startX);
  assert(std::abs(rider->position.x - cart->position.x) < 1e-6);
  assert(std::abs(rider->position.z - cart->position.z) < 1e-6);

  rider->stopRiding();
  assert(!rider->isPassenger());
  assert(!cart->isVehicle());
  assert(rider->boardingCooldown == 60);
  assert(!rider->startRiding(*cart, false, false));
  rider = std::make_shared<StepProbeEntity>("minecraft:pig");
  rider->setPos(cart->position);
  world.addEntity(rider);
  assert(rider->startRiding(*cart, true, false));

  // The native weak-link adapter must reject an unowned endpoint without
  // detaching the current rider or leaving a phantom occupied seat.
  StepProbeEntity unowned("minecraft:pig");
  assert(!rider->startRiding(unowned, true, false));
  assert(cart->hasPassenger(*rider) && !unowned.isVehicle());
  auto child = std::make_shared<StepProbeEntity>("minecraft:pig");
  child->setPos(rider->position);
  world.addEntity(child);
  assert(child->startRiding(*rider, true, false));
  assert(cart->hasIndirectPassenger(*child));
  assert(!cart->hasPassenger(*child));
  assert(&child->getRootVehicle() == cart.get());
  assert(!cart->startRiding(*child, true, false));
  rider->discard();
  assert(!cart->isVehicle() && !child->isPassenger());
  assert(child->boardingCooldown == 60);
  assert(!rider->isVehicle() && !rider->isPassenger());
}

void testEntitiesInPreservesSectionInsertionOrder() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  auto e1 = std::make_shared<StepProbeEntity>();
  e1->setPos({2.5, 64.0, 2.5});
  auto e2 = std::make_shared<StepProbeEntity>();
  e2->setPos({3.0, 64.0, 2.5});
  world.addEntity(e1);
  world.addEntity(e2);
  assert(e1->id < e2->id);

  // Move e1 out of section (0,4,0) and back in so e1 sits at the tail of that
  // section's insertion list after e2.
  const Vec3 p0 = e1->position;
  const Vec3 otherSection{18.5, 64.0, 2.5};
  e1->setPos(otherSection);
  world.synchronizeEntityAfterMove(*e1, p0);
  e1->setPos(p0);
  world.synchronizeEntityAfterMove(*e1, otherSection);

  const auto found = world.entitiesIn({1.0, 63.0, 1.0, 5.0, 67.0, 5.0});
  assert(found.size() == 2);
  assert(found[0] == e2.get());
  assert(found[1] == e1.get());
}

void assertBucketInvariants(const EntitySectionBucket &bucket) {
  assert(bucket.entities.size() == bucket.boxes.size());
  assert(bucket.entities.size() == bucket.posXZ.size());
  assert(bucket.entities.size() == bucket.typeIds.size());
  std::size_t live = 0;
  std::size_t pushables = 0;
  std::size_t hardColliders = 0;
  std::size_t minecarts = 0;
  std::size_t items = 0;
  std::size_t simplePushTargets = 0;
  for (std::size_t i = 0; i < bucket.entities.size(); ++i) {
    const Entity *e = bucket.entities[i];
    if (e == nullptr) {
      assert(!bucket.active.test(i));
      assert(!bucket.pushable.test(i));
      assert(!bucket.hardCollider.test(i));
      assert(!bucket.minecart.test(i));
      assert(!bucket.item.test(i));
      assert(!bucket.simplePushTarget.test(i));
      continue;
    }
    ++live;
    assert(e->entitySectionIndex == i);
    const Aabb expected = e->boundingBox();
    const Aabb &cached = bucket.boxes[i];
    assert(cached.minX == expected.minX && cached.minY == expected.minY &&
           cached.minZ == expected.minZ && cached.maxX == expected.maxX &&
           cached.maxY == expected.maxY && cached.maxZ == expected.maxZ);
    assert(bucket.posXZ[i].x == e->position.x &&
           bucket.posXZ[i].z == e->position.z);
    const bool expectedSimple =
        !e->isRemoved() && e->isPushable() && !e->isPlayer() && !e->noPhysics &&
        !e->isPassenger() && !e->isVehicle() && !e->isVehicleEntity() &&
        !e->canBeCollidedWith() && !e->hasDynamicPushability();
    assert(bucket.active.test(i) == !e->isRemoved());
    assert(bucket.pushable.test(i) == e->isPushable());
    assert(bucket.hardCollider.test(i) == e->canBeCollidedWith());
    assert(bucket.minecart.test(i) == e->isMinecart());
    assert(bucket.item.test(i) == e->isItemEntity());
    assert(bucket.simplePushTarget.test(i) == expectedSimple);
    pushables += e->isPushable() ? 1u : 0u;
    hardColliders += e->canBeCollidedWith() ? 1u : 0u;
    minecarts += e->isMinecart() ? 1u : 0u;
    items += e->isItemEntity() ? 1u : 0u;
    simplePushTargets += expectedSimple ? 1u : 0u;
  }
  assert(bucket.liveCount() == live);
  assert(bucket.pushable.count == pushables);
  assert(bucket.hardCollider.count == hardColliders);
  assert(bucket.minecart.count == minecarts);
  assert(bucket.item.count == items);
  assert(bucket.simplePushTarget.count == simplePushTargets);
  std::size_t liveTypePlanes = 0;
  for (std::size_t p = 0; p < bucket.typePlanes.size(); ++p) {
    if (p > 0u)
      assert(bucket.typePlanes[p - 1u].typeId < bucket.typePlanes[p].typeId);
    const bool isLive = !bucket.typePlanes[p].bits.empty();
    assert(bucket.hasType(bucket.typePlanes[p].typeId) == isLive);
    if (isLive) {
      ++liveTypePlanes;
      assert(bucket.findTypePlane(bucket.typePlanes[p].typeId) ==
             &bucket.typePlanes[p].bits);
    } else {
      assert(bucket.findTypePlane(bucket.typePlanes[p].typeId) == nullptr);
    }
  }
  assert(bucket.liveTypePlaneCount() == liveTypePlanes);
  assert(bucket.hasDeadTypePlanes() ==
         (bucket.typePlanes.size() > liveTypePlanes));
  for (std::size_t i = 0; i < bucket.entities.size(); ++i) {
    if (bucket.active.test(i) &&
        bucket.typeIds[i] < EntitySectionBucket::kMaxIndexedTypeId) {
      const auto *tp = bucket.findTypePlane(bucket.typeIds[i]);
      assert(tp != nullptr && tp->test(i));
    }
  }
  if (bucket.size() <= 64u) {
    assert(bucket.active.overflowWords.empty());
    assert(bucket.pushable.overflowWords.empty());
    assert(bucket.hardCollider.overflowWords.empty());
    assert(bucket.minecart.overflowWords.empty());
    assert(bucket.item.overflowWords.empty());
    assert(bucket.simplePushTarget.overflowWords.empty());
  } else {
    const std::size_t words = bucket.wordCount();
    assert(bucket.active.overflowWords.size() == words);
    assert(bucket.pushable.overflowWords.size() == words);
    assert(bucket.hardCollider.overflowWords.size() == words);
    assert(bucket.minecart.overflowWords.size() == words);
    assert(bucket.item.overflowWords.size() == words);
    assert(bucket.simplePushTarget.overflowWords.size() == words);
  }
}

void testEntitySectionBucketBoxOrderAndBitmaps() {
  World world;
  world.loadChunk(0, 0);
  // Fill one section with > 64 entities so BitPlane spills into overflowWords
  // and later shrinks back cleanly when tombstones cross the compaction threshold.
  std::vector<std::shared_ptr<Entity>> created;
  for (int i = 0; i < 66; ++i) {
    auto item = std::make_shared<ItemEntity>(
        world, Vec3{2.0 + (i % 8) * 0.5, 65.0, 2.0 + (i / 8) * 0.5},
        itemStack("minecraft:stone", 1));
    world.addEntity(item);
    created.push_back(item);
  }
  auto walker = std::make_shared<StepProbeEntity>();
  walker->setPos(4.5, 65.0, 4.5);
  world.addEntity(walker);
  created.push_back(walker);

  auto cart = std::make_shared<Minecart>(world, Vec3{6.5, 65.0, 6.5});
  world.addEntity(cart);
  created.push_back(cart);

  auto stand = std::make_shared<ArmorStand>(world, Vec3{8.5, 65.0, 8.5});
  world.addEntity(stand);
  created.push_back(stand);

  auto boat =
      std::make_shared<Boat>(world, Vec3{10.5, 65.0, 10.5}, "minecraft:oak_boat",
                             "minecraft:oak_boat");
  world.addEntity(boat);
  created.push_back(boat);

  const std::uint64_t key = walker->entitySection;
  const EntitySectionBucket *bucket = world.findEntitySectionBucket(key);
  assert(bucket != nullptr);
  assert(bucket->size() == 70);
  assert(bucket->liveCount() == 70);
  assert(!bucket->active.overflowWords.empty());
  assertBucketInvariants(*bucket);

  // Same-section setPos() updates cached box in-place immediately.
  cart->setPos(7.5, 65.0, 6.5);
  assert(bucket->boxes[cart->entitySectionIndex].minX ==
         cart->boundingBox().minX);
  assert(!world.getEntityCollisions(
                  nullptr, {7.0, 64.8, 6.0, 8.0, 65.9, 7.0})
              .empty());
  assert(world.getEntityCollisions(
                 nullptr, {6.0, 64.8, 6.0, 7.0, 65.9, 7.0})
             .empty());

  // refreshDimensions() updates cached box height immediately in-place.
  walker->setPose(Pose::Crouching);
  walker->refreshDimensions();
  assert(std::abs(bucket->boxes[walker->entitySectionIndex].getYsize() - 1.5) <
         1e-5);
  assertBucketInvariants(*bucket);

  // Remove 6 entities in the middle (indices 10..15): O(1) tombstones leave
  // trailing entities' indices untouched (<50% holes -> no compaction yet).
  const std::uint32_t boatIndexBefore = boat->entitySectionIndex;
  for (int i = 10; i < 16; ++i)
    created[static_cast<std::size_t>(i)]->discard();
  for (int i = 10; i < 16; ++i)
    assert(created[static_cast<std::size_t>(i)]->entitySectionIndex ==
           Entity::kInvalidSectionIndex);
  bucket = world.findEntitySectionBucket(key);
  assert(bucket != nullptr);
  assert(bucket->liveCount() == 64);
  assert(bucket->size() == 70);
  assert(boat->entitySectionIndex == boatIndexBefore);
  assertBucketInvariants(*bucket);

  // Remove 29 more items (indices 16..44 -> 35 live out of 70, exact 50%):
  // crosses the compaction threshold, packs tightly to 35, shrinks overflow -> inline,
  // and preserves exact insertion order.
  for (int i = 16; i < 45; ++i)
    created[static_cast<std::size_t>(i)]->discard();
  bucket = world.findEntitySectionBucket(key);
  assert(bucket != nullptr);
  assert(bucket->liveCount() == 35);
  assert(bucket->size() == 35);
  assert(bucket->active.overflowWords.empty());
  assertBucketInvariants(*bucket);
  // Removing one more (index 45 -> 34 live) leaves a single tombstone without
  // re-compacting (<64 slots hysteresis) while still preserving query order.
  created[45]->discard();
  bucket = world.findEntitySectionBucket(key);
  assert(bucket != nullptr);
  assert(bucket->liveCount() == 34);
  assert(bucket->size() == 35);
  assert(bucket->active.overflowWords.empty());
  assertBucketInvariants(*bucket);
  std::vector<Entity *> expectedOrder;
  for (int i = 0; i < 70; ++i) {
    if (i >= 10 && i < 46)
      continue;
    expectedOrder.push_back(created[static_cast<std::size_t>(i)].get());
  }
  const auto queried = world.entitiesIn({0.0, 63.0, 0.0, 16.0, 68.0, 16.0});
  assert(queried == expectedOrder);

  world.tickEntities();
  assert(world.entities.size() == 34);
  bucket = world.findEntitySectionBucket(key);
  assert(bucket != nullptr);
  assert(bucket->liveCount() == 34);
  assertBucketInvariants(*bucket);
}

class PushProbeLiving final : public LivingEntity {
public:
  PushProbeLiving() : LivingEntity("minecraft:zombie") {}
  using LivingEntity::pushEntities;
};

void testNonPushableFilteringAndSameTickDiscard() {
  World world;
  world.loadChunk(0, 0);
  for (int x = 0; x < 16; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);

  auto mobA = std::make_shared<PushProbeLiving>();
  mobA->setPos(4.5, 64.0, 4.5);
  auto mobB = std::make_shared<PushProbeLiving>();
  mobB->setPos(4.7, 64.0, 4.5);
  auto item = std::make_shared<ItemEntity>(world, Vec3{4.6, 64.0, 4.5},
                                           itemStack("minecraft:iron_ingot", 1));
  auto tnt = std::make_shared<PrimedTnt>(world, Vec3{4.6, 64.0, 4.5});
  auto stand = std::make_shared<ArmorStand>(world, Vec3{4.6, 64.0, 4.5});
  auto deadMob = std::make_shared<PushProbeLiving>();
  deadMob->setPos(4.6, 64.0, 4.5);
  auto player = std::make_shared<ServerPlayer>(world, Vec3{4.6, 64.0, 4.5});

  world.addEntity(mobA);
  world.addEntity(mobB);
  world.addEntity(item);
  world.addEntity(tnt);
  world.addEntity(stand);
  world.addEntity(deadMob);
  world.addEntity(player);

  deadMob->setHealth(0.0f);
  player->setSpectator(true);
  item->setDeltaMovement(0.0, 0.0, 0.0);
  tnt->setDeltaMovement(0.0, 0.0, 0.0);

  const EntitySectionBucket *bucket =
      world.findEntitySectionBucket(mobA->entitySection);
  assert(bucket != nullptr);
  // Only mobA and mobB are pushable among the 7 overlapping entities.
  assert(bucket->pushable.count == 2);
  assertBucketInvariants(*bucket);

  mobA->pushEntities(world);
  assert(item->deltaMovement.lengthSqr() == 0.0);
  assert(tnt->deltaMovement.lengthSqr() == 0.0);
  assert(stand->deltaMovement.lengthSqr() == 0.0);
  assert(deadMob->deltaMovement.lengthSqr() == 0.0);
  assert(player->deltaMovement.lengthSqr() == 0.0);
  assert(mobA->deltaMovement.lengthSqr() > 0.0);
  assert(mobB->deltaMovement.lengthSqr() > 0.0);

  // Toggling player out of spectator restores pushable bit immediately.
  player->setSpectator(false);
  assert(bucket->pushable.count == 3);
  assert(bucket->pushable.test(player->entitySectionIndex));

  // Mid-tick discard of a hard collider immediately hides it before cleanup.
  auto boat =
      std::make_shared<Boat>(world, Vec3{8.5, 65.0, 8.5}, "minecraft:oak_boat",
                             "minecraft:oak_boat");
  world.addEntity(boat);
  const Aabb boatQuery = boat->boundingBox().inflate(0.1, -0.01, 0.1);
  assert(!world.noCollision(nullptr, boatQuery));
  boat->discard();
  assert(world.getEntityCollisions(nullptr, boatQuery).empty());
  assert(world.noCollision(nullptr, boatQuery));

  // Verify Minecart bitmap filter + hasCustomEntityCollision vs normal entity.
  auto cart = std::make_shared<Minecart>(world, Vec3{11.5, 64.0625, 11.5});
  auto cartStand = std::make_shared<ArmorStand>(world, Vec3{11.6, 64.0, 11.5});
  world.addEntity(cart);
  world.addEntity(cartStand);
  assert(cart->deltaMovement.lengthSqr() == 0.0);
  cartStand->pushEntities(world);
  assert(cart->deltaMovement.lengthSqr() > 0.0);
}

void testIndexedEntityLookups() {
  World world;
  auto &index = world.entitySectionManager();
  auto first = std::make_shared<LivingEntity>("minecraft:villager");
  auto second = std::make_shared<LivingEntity>("minecraft:zombie");
  first->setPos(16.1, 64, 0);
  second->setPos(15.9, 64, 0);
  assert(world.addEntityWithId(first, 90));
  assert(world.addEntityWithId(second, 12));
  assert(index.villagerIds() == std::vector<int>{90});
  index.updateChunkVisibility(1, 0, EntitySectionVisibility::Hidden);
  assert(!index.tickList().contains(90));
  assert(index.findById(90) == first && index.findByUuid(first->uuid) == first);
  const auto oldUuid = first->uuid;
  assert(!EntitySectionManager::setUuid(*first, second->uuid));
  assert(index.findByUuid(second->uuid) == second);
  assert(first->uuid == oldUuid && index.findByUuid(oldUuid) == first);
  assert(EntitySectionManager::setUuid(*first, {4, 3, 2, 1}));
  assert(!index.findByUuid(oldUuid) && index.findByUuid(first->uuid) == first);
  auto duplicate = std::make_shared<StepProbeEntity>();
  assert(!world.addEntityWithId(duplicate, 90));
  assert(index.findById(90) == first);
  const Aabb box{15.8, 63, -1, 16.2, 66, 1};
  const auto checkOrder = [&] {
    const auto hits = index.livingInBox(box);
    assert(hits.size() == 2 && hits[0] == first && hits[1] == second);
  };
  checkOrder();
  first->setPos(-40, 64, 0);
  assert(index.livingInBox(box).size() == 1);
  first->setPos(16.1, 64, 0);
  checkOrder();
  assert(index.findFirstByIdOrUuid(12, first->uuid) == first);
  assert(index.findFirstByIdOrUuid(90, second->uuid) == first);

  // Stale numeric ID and reattached UUID must retain each caller's priority.
  PrimedTnt tnt(world, {}, {});
  tnt.setOwner(first.get());
  EvokerFangs fangs;
  fangs.setOwner(first.get());
  assert(world.detachEntityForDimensionTransfer(first));
  assert(!index.findById(90) && !index.findByUuid(first->uuid));
  assert(index.villagerIds().empty());
  assert(world.addEntityWithId(first, 55));
  auto reused = std::make_shared<LivingEntity>("minecraft:zombie");
  assert(world.addEntityWithId(reused, 90));
  assert(tnt.getOwner(world) == first.get());
  assert(fangs.getOwner(world) == reused.get());
  reused->discard();
  assert(fangs.getOwner(world) == first.get());
  assert(!index.findById(90));
  first->discard();
  assert(!tnt.getOwner(world) && !fangs.getOwner(world));

  auto slime = std::make_shared<Slime>();
  slime->setPos(36.0, 64, 0);
  assert(world.addEntity(slime));
  assert(index.livingInBox(box).size() == 1);
  slime->setSize(100, true);
  assert(slime->boundingBox().intersects(box));
  auto hits = index.livingInBox(box);
  assert(hits.size() == 2 && hits.front() == second && hits.back() == slime);

  // Session registers the player before loading its saved playerdata.
  auto player = std::make_shared<ServerPlayer>(world, Vec3{0.5, 64, 0.5});
  assert(world.addEntity(player));
  const auto loginUuid = player->uuid;
  ServerPlayer saved(world, Vec3{1.5, 64, 0.5});
  saved.uuid = {10, 20, 30, 40};
  PlayerDataStorage::decodePlayer(*player, PlayerDataStorage::encodePlayer(saved));
  assert(index.findByUuid(saved.uuid) == player && !index.hasUuid(loginUuid));
  const auto restored = saved.uuid;
  saved.uuid = second->uuid;
  PlayerDataStorage::decodePlayer(*player, PlayerDataStorage::encodePlayer(saved));
  assert(player->uuid == restored && index.findByUuid(restored) == player);
  assert(index.findByUuid(second->uuid) == second);
}

void testImmediateOnMoveAndOnRemoveLifecycle() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);

  std::vector<int> removedIds;
  world.observers().entityRemovedObserver = [&](int id) { removedIds.push_back(id); };

  auto boat =
      std::make_shared<Boat>(world, Vec3{2.5, 65.0, 2.5}, "minecraft:oak_boat",
                             "minecraft:oak_boat");
  world.addEntity(boat);
  const std::uint64_t secA = boat->entitySection;
  const auto savedUuid = boat->uuid;
  assert(world.findEntitySectionBucket(secA) != nullptr);
  assert(world.entitySectionStorage().totalHardColliders() == 1u);

  // Cross-section setPos() immediately migrates bucket and deletes empty old section.
  boat->setPos(18.5, 81.0, 2.5);
  const std::uint64_t secB = boat->entitySection;
  assert(secB != secA);
  assert(world.findEntitySectionBucket(secA) == nullptr);
  assert(world.findEntitySectionBucket(secB) != nullptr);
  assert(world.entitiesIn({1.0, 64.0, 1.0, 4.0, 67.0, 4.0}).empty());
  const auto foundB = world.entitiesIn({17.0, 80.0, 1.0, 20.0, 83.0, 4.0});
  assert(foundB.size() == 1u && foundB[0] == boat.get());
  assert(world.entitySectionStorage().totalHardColliders() == 1u);

  // Immediate onRemove on discard(): removes bucket, frees UUID, fires observer,
  // and drops global collider count before tickEntities().
  const int boatId = boat->id;
  boat->discard();
  assert(world.findEntitySectionBucket(secB) == nullptr);
  assert(world.entitiesIn({17.0, 80.0, 1.0, 20.0, 83.0, 4.0}).empty());
  assert(world.entitySectionStorage().totalHardColliders() == 0u);
  assert(!world.hasEntityUuid(savedUuid));
  assert(removedIds.size() == 1u && removedIds[0] == boatId);

  // Double discard() is idempotent and does not fire observer twice.
  boat->discard();
  assert(removedIds.size() == 1u);

  // Freed UUID can be reused immediately before tickEntities() sweeps World::entities.
  auto replacement =
      std::make_shared<Boat>(world, Vec3{2.5, 65.0, 2.5}, "minecraft:oak_boat",
                             "minecraft:oak_boat");
  replacement->uuid = savedUuid;
  world.addEntity(replacement);
  assert(world.hasEntityUuid(savedUuid));
  assert(world.entitySectionStorage().totalHardColliders() == 1u);

  world.tickEntities();
  assert(world.entities.size() == 1u && world.entities[0] == replacement);
}

class TickOrderProbe final : public Entity {
public:
  TickOrderProbe(int tag, std::vector<int> &log,
                 std::function<void(World &)> action = {})
      : Entity("minecraft:item"), tag_(tag), log_(log),
        action_(std::move(action)) {}
  void tick(World &world) override {
    log_.push_back(tag_);
    if (action_) {
      auto fn = std::move(action_);
      fn(world);
    }
  }

private:
  int tag_;
  std::vector<int> &log_;
  std::function<void(World &)> action_;
};

void testEntityTickListCopyOnWriteAndOrder() {
  World world;
  world.loadChunk(0, 0);
  std::vector<int> log;

  std::shared_ptr<TickOrderProbe> e2;
  std::shared_ptr<TickOrderProbe> e4;
  auto e1 = std::make_shared<TickOrderProbe>(1, log, [&](World &w) {
    // Discard e2 (later in this tick) and spawn e4 (must wait until next tick).
    e2->discard();
    e4 = std::make_shared<TickOrderProbe>(4, log);
    e4->setPos(4.5, 65.0, 4.5);
    w.addEntity(e4);
  });
  e2 = std::make_shared<TickOrderProbe>(2, log);
  auto e3 = std::make_shared<TickOrderProbe>(3, log);
  e1->setPos(2.5, 65.0, 2.5);
  e2->setPos(3.5, 65.0, 2.5);
  e3->setPos(4.5, 65.0, 2.5);
  world.addEntity(e1);
  world.addEntity(e2);
  world.addEntity(e3);

  // Tick 1: e1 runs, discards e2 (skipped), spawns e4 (deferred); e3 still runs.
  world.tickEntities();
  assert((log == std::vector<int>{1, 3}));
  assert(world.entities.size() == 3u);

  // Tick 2: e1, e3, e4 run in exact insertion order with zero mutations.
  log.clear();
  world.tickEntities();
  assert((log == std::vector<int>{1, 3, 4}));

  // Tick 3: steady-state second tick with zero mutations.
  log.clear();
  world.tickEntities();
  assert((log == std::vector<int>{1, 3, 4}));
}

void testWorldMovePreservesEntityLifecycleCallbacks() {
  World w1;
  w1.loadChunk(0, 0);
  w1.loadChunk(1, 0);
  auto mob = std::make_shared<PushProbeLiving>();
  mob->setPos(2.5, 65.0, 2.5);
  w1.addEntity(mob);
  const std::uint64_t sec0 = mob->entitySection;

  World w2(std::move(w1));
  std::vector<int> removedIds;
  w2.observers().entityRemovedObserver = [&](int id) { removedIds.push_back(id); };

  // Cross-section move on moved-to World updates storage cleanly.
  mob->setPos(18.5, 65.0, 2.5);
  assert(mob->entitySection != sec0);
  assert(w2.findEntitySectionBucket(sec0) == nullptr);
  assert(w2.findEntitySectionBucket(mob->entitySection) != nullptr);
  assert(w2.entitiesIn({17.0, 64.0, 1.0, 20.0, 68.0, 4.0}).size() == 1u);

  // Discard on moved-to World fires observer on w2 and cleans up storage.
  const int mobId = mob->id;
  mob->discard();
  assert(removedIds.size() == 1u && removedIds[0] == mobId);
  assert(w2.findEntitySectionBucket(mob->entitySection) == nullptr);
  w2.tickEntities();
  assert(w2.entities.empty());
}

void testSectionStorageFastPathMatchesFallbackOrder() {
  World world;
  // Populate entities across negative and positive X, Y, Z spanning 0.
  const int xs[] = {-2, -1, 0, 1};
  const int ys[] = {-2, -1, 0, 1};
  const int zs[] = {-2, -1, 0, 1};
  for (int sx : xs) {
    for (int sy : ys) {
      for (int sz : zs) {
        auto e = std::make_shared<ItemEntity>(
            world,
            Vec3{sx * 16.0 + 8.0, sy * 16.0 + 8.0, sz * 16.0 + 8.0},
            itemStack("minecraft:stone", 1));
        world.addEntity(e);
      }
    }
  }

  const auto &storage = world.entitySectionStorage();
  const std::vector<Aabb> boxes = {
      {-20.0, -20.0, -20.0, 20.0, 20.0, 20.0},
      {-2.0, -2.0, -2.0, 2.0, 2.0, 2.0},
      {-30.0, 0.0, -30.0, -1.0, 25.0, -1.0},
      {0.0, -25.0, 0.0, 25.0, -1.0, 25.0},
      {-10.0, -10.0, 0.0, 10.0, 10.0, 20.0},
  };
  for (const Aabb &box : boxes) {
    std::vector<std::uint64_t> fastOrder;
    std::vector<std::uint64_t> slowOrder;
    storage.forEachAccessibleNonEmptySection(
        box, [&](const EntitySectionBucket &bucket) {
          assert(!bucket.entities.empty());
          fastOrder.push_back(bucket.entities.front()->entitySection);
        });
    storage.forEachAccessibleNonEmptySectionSlow(
        box, [&](const EntitySectionBucket &bucket) {
          assert(!bucket.entities.empty());
          slowOrder.push_back(bucket.entities.front()->entitySection);
        });
    assert(!fastOrder.empty());
    assert(fastOrder == slowOrder);
  }

  // Also test out-of-range Y sections (sy = -40 and sy = 40) fall back cleanly.
  auto lowEntity = std::make_shared<ItemEntity>(
      world, Vec3{8.0, -40.0 * 16.0 + 8.0, 8.0},
      itemStack("minecraft:stone", 1));
  auto highEntity = std::make_shared<ItemEntity>(
      world, Vec3{8.0, 40.0 * 16.0 + 8.0, 8.0},
      itemStack("minecraft:stone", 1));
  world.addEntity(lowEntity);
  world.addEntity(highEntity);
  assert(world.entitiesIn({0.0, -645.0, 0.0, 16.0, -625.0, 16.0}).size() == 1u);
  assert(world.entitiesIn({0.0, 640.0, 0.0, 16.0, 660.0, 16.0}).size() == 1u);
  lowEntity->discard();
  highEntity->discard();
  // Once out-of-range entities are removed, fast path matches slow path again.
  std::vector<std::uint64_t> fastAfter;
  std::vector<std::uint64_t> slowAfter;
  const Aabb spanAll{-20.0, -20.0, -20.0, 20.0, 20.0, 20.0};
  storage.forEachAccessibleNonEmptySection(
      spanAll, [&](const EntitySectionBucket &bucket) {
        fastAfter.push_back(bucket.entities.front()->entitySection);
      });
  storage.forEachAccessibleNonEmptySectionSlow(
      spanAll, [&](const EntitySectionBucket &bucket) {
        slowAfter.push_back(bucket.entities.front()->entitySection);
      });
  assert(fastAfter == slowAfter);
}

void testTombstoneAndCompactionPreservesInsertionOrder() {
  World world;
  world.loadChunk(0, 0);
  const Aabb fullSec{0.0, 63.0, 0.0, 16.0, 68.0, 16.0};

  // Interleave appends, middle tombstones, tail trims, and compaction across
  // >64 and <=64 boundaries, asserting exact insertion order at every step.
  std::vector<std::shared_ptr<Entity>> expected;
  auto spawnMix = [&](int count) {
    for (int i = 0; i < count; ++i) {
      std::shared_ptr<Entity> e;
      if (i % 7 == 0) {
        e = std::make_shared<Boat>(world, Vec3{4.5, 65.0, 4.5},
                                   "minecraft:oak_boat", "minecraft:oak_boat");
      } else if (i % 5 == 0) {
        e = std::make_shared<Minecart>(world, Vec3{5.5, 65.0, 5.5});
      } else if (i % 3 == 0) {
        auto mob = std::make_shared<PushProbeLiving>();
        mob->setPos(6.5, 65.0, 6.5);
        e = mob;
      } else {
        e = std::make_shared<ItemEntity>(world, Vec3{7.5, 65.0, 7.5},
                                         itemStack("minecraft:stone", 1));
      }
      world.addEntity(e);
      expected.push_back(e);
    }
  };

  auto checkOrder = [&] {
    std::vector<Entity *> expectedPtrs;
    expectedPtrs.reserve(expected.size());
    for (const auto &e : expected)
      expectedPtrs.push_back(e.get());
    assert(world.entitiesIn(fullSec) == expectedPtrs);
    if (!expected.empty()) {
      const EntitySectionBucket *b =
          world.findEntitySectionBucket(expected.front()->entitySection);
      assert(b != nullptr);
      assertBucketInvariants(*b);
    }
  };

  spawnMix(100);
  checkOrder();

  // Remove 20 scattered middle elements (80/100 live -> tombstones, no compact yet).
  for (int i = 19; i >= 0; --i) {
    const std::size_t idx = static_cast<std::size_t>(i * 4 + 1);
    expected[idx]->discard();
    expected.erase(expected.begin() + static_cast<std::ptrdiff_t>(idx));
  }
  const std::uint64_t secKey = expected.front()->entitySection;
  assert(world.findEntitySectionBucket(secKey)->size() == 100);
  assert(world.findEntitySectionBucket(secKey)->liveCount() == 80);
  checkOrder();

  // Append 10 new entities while tombstones are present; new ones must appear strictly after.
  spawnMix(10);
  assert(world.findEntitySectionBucket(secKey)->size() == 110);
  assert(world.findEntitySectionBucket(secKey)->liveCount() == 90);
  checkOrder();

  // Remove trailing elements to exercise tail-trimming + trailing-tombstone reclaim.
  for (int i = 0; i < 5; ++i) {
    expected.back()->discard();
    expected.pop_back();
  }
  assert(world.findEntitySectionBucket(secKey)->size() == 105);
  checkOrder();

  // Remove enough elements from the front to hit compaction (52*2 <= 105).
  while (expected.size() > 52) {
    expected.front()->discard();
    expected.erase(expected.begin());
  }
  const EntitySectionBucket *afterCompact = world.findEntitySectionBucket(secKey);
  assert(afterCompact != nullptr);
  assert(afterCompact->size() == 52);
  assert(afterCompact->liveCount() == 52);
  assert(afterCompact->active.overflowWords.empty());
  checkOrder();
  // Remove two more from the compacted <=64 bucket (tombstones without re-compact).
  for (int i = 0; i < 2; ++i) {
    expected.front()->discard();
    expected.erase(expected.begin());
  }
  assert(world.findEntitySectionBucket(secKey)->liveCount() == 50);
  assert(world.findEntitySectionBucket(secKey)->size() == 52);
  checkOrder();

  // Remove remaining entities; empty section must be cleaned up immediately.
  while (!expected.empty()) {
    expected.back()->discard();
    expected.pop_back();
  }
  assert(world.findEntitySectionBucket(secKey) == nullptr);
  assert(world.entitySectionStorage().totalHardColliders() == 0u);
  assert(world.entitySectionStorage().totalPushables() == 0u);
  assert(world.entitiesIn(fullSec).empty());
}

class PushObserverLiving final : public LivingEntity {
public:
  explicit PushObserverLiving(
      std::function<void(World &, PushObserverLiving &)> onPreTick = {},
      std::function<void(World &, PushObserverLiving &)> onPostTick = {})
      : LivingEntity("minecraft:zombie"), onPreTick_(std::move(onPreTick)),
        onPostTick_(std::move(onPostTick)) {}
  using LivingEntity::pushEntities;

  void travel(World &world, Vec3 input) override {
    if (!skipTravel)
      LivingEntity::travel(world, input);
  }

  void tick(World &world) override {
    entryDelta = deltaMovement;
    entryMotionRevision = motionRevision;
    if (onPreTick_)
      onPreTick_(world, *this);
    LivingEntity::tick(world);
    if (onPostTick_)
      onPostTick_(world, *this);
  }

  bool skipTravel = false;
  Vec3 entryDelta{};
  std::uint64_t entryMotionRevision = 0;

private:
  std::function<void(World &, PushObserverLiving &)> onPreTick_;
  std::function<void(World &, PushObserverLiving &)> onPostTick_;
};

void buildStoneFloor(World &world, int chunkX, int chunkZ) {
  world.loadChunk(chunkX, chunkZ);
  for (int x = chunkX * 16; x < chunkX * 16 + 16; ++x)
    for (int z = chunkZ * 16; z < chunkZ * 16 + 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);
}

void testSoaPushIntraTickOrderAndDirectCall() {
  World world;
  buildStoneFloor(world, 0, 0);

  auto mobA = std::make_shared<PushObserverLiving>();
  mobA->setPos(4.5, 64.0, 4.5);
  mobA->onGround = true;
  auto mobB = std::make_shared<PushObserverLiving>();
  mobB->setPos(4.7, 64.0, 4.5);
  mobB->onGround = true;

  // Direct pushEntities() outside World::tickEntities() must update target immediately.
  world.addEntity(mobA);
  world.addEntity(mobB);
  const EntitySectionBucket *bucket =
      world.findEntitySectionBucket(mobA->entitySection);
  assert(bucket != nullptr);
  assertBucketInvariants(*bucket);

  mobA->pushEntities(world);
  const double expectedPush = std::sqrt(0.2) * 0.05;
  assert(std::abs(mobA->deltaMovement.x - (-expectedPush)) < 1e-12);
  assert(std::abs(mobB->deltaMovement.x - expectedPush) < 1e-12);
  assert(mobA->motionRevision == 1u);
  assert(mobB->motionRevision == 1u);

  // Reset velocities and test intra-tick push order parity during tickEntities().
  mobA->setPos(4.5, 64.0, 4.5);
  mobB->setPos(4.7, 64.0, 4.5);
  mobA->deltaMovement = {};
  mobB->deltaMovement = {};
  mobA->motionRevision = 0;
  mobB->motionRevision = 0;

  // Hook mobA post-tick to assert mobB already received the direct push impulse.
  bool sawPushBeforeMobBTick = false;
  auto mobA2 = std::make_shared<PushObserverLiving>(
      std::function<void(World &, PushObserverLiving &)>{},
      [&](World &w, PushObserverLiving &) {
        const EntitySectionBucket *b =
            w.findEntitySectionBucket(mobB->entitySection);
        assert(b != nullptr);
        sawPushBeforeMobBTick = (mobB->motionRevision >= 1u &&
                                 mobB->deltaMovement.x > 0.01);
        assertBucketInvariants(*b);
      });
  mobA2->setPos(4.5, 64.0, 4.5);
  mobA2->onGround = true;

  World world2;
  buildStoneFloor(world2, 0, 0);
  auto mobB2 = std::make_shared<PushObserverLiving>();
  mobB2->setPos(4.7, 64.0, 4.5);
  mobB2->onGround = true;
  mobB = mobB2;
  world2.addEntity(mobA2);
  world2.addEntity(mobB2);

  world2.tickEntities();
  assert(sawPushBeforeMobBTick);
  // mobB2 must have received mobA2's push BEFORE mobB2.tick() started.
  assert(mobB2->entryMotionRevision >= 1u);
  assert(mobB2->entryDelta.x > 0.01);
  // mobA2 must have received mobB2's push by end of tickEntities().
  assert(mobA2->motionRevision >= 2u);
  assert(mobA2->deltaMovement.x < 0.0);
  const EntitySectionBucket *b2 =
      world2.findEntitySectionBucket(mobA2->entitySection);
  assert(b2 != nullptr);
  assertBucketInvariants(*b2);
}

void testSoaPushSurvivesCompaction() {
  World world;
  buildStoneFloor(world, 0, 0);

  std::vector<std::shared_ptr<PushObserverLiving>> mobs;
  // First mob triggers pushes onto > 64 mobs, then discards indices 1..40 in postTick
  // to force EntitySectionBucket::compact() from overflow -> inline.
  auto pusher = std::make_shared<PushObserverLiving>(
      std::function<void(World &, PushObserverLiving &)>{},
      [&](World &w, PushObserverLiving &) {
        const EntitySectionBucket *bucket =
            w.findEntitySectionBucket(mobs.front()->entitySection);
        assert(bucket != nullptr);
        assert(bucket->size() == 80u);
        assert(!bucket->simplePushTarget.overflowWords.empty());
        assertBucketInvariants(*bucket);

        for (std::size_t i = 1; i <= 40; ++i) {
          assert(mobs[i]->motionRevision >= 1u);
          assert(mobs[i]->deltaMovement.x > 0.0);
          mobs[i]->discard();
        }
        // 40 live out of 80 -> compacted below 64 (overflow -> inline).
        bucket = w.findEntitySectionBucket(mobs.front()->entitySection);
        assert(bucket != nullptr);
        assert(bucket->size() == 40u);
        assert(bucket->liveCount() == 40u);
        assert(bucket->simplePushTarget.overflowWords.empty());
        assertBucketInvariants(*bucket);
      });
  pusher->setPos(5.0, 64.0, 5.0);
  pusher->onGround = true;
  world.addEntity(pusher);
  mobs.push_back(pusher);

  for (int i = 1; i < 80; ++i) {
    auto m = std::make_shared<PushObserverLiving>();
    m->setPos(5.2, 64.0, 5.0);
    m->onGround = true;
    m->skipTravel = true;
    world.addEntity(m);
    mobs.push_back(m);
  }

  world.tickEntities();
  const EntitySectionBucket *bucket =
      world.findEntitySectionBucket(pusher->entitySection);
  assert(bucket != nullptr);
  assertBucketInvariants(*bucket);

  // Every surviving mob (indices 41..79) must have received its exact push before its tick!
  const double expectedPush = std::sqrt(0.2) * 0.05;
  for (std::size_t i = 41; i < mobs.size(); ++i) {
    assert(mobs[i]->entryMotionRevision >= 1u);
    assert(std::abs(mobs[i]->entryDelta.x - expectedPush) < 1e-12);
  }
}

void testSoaPushFlushesOnMoveDiscardAndExplode() {
  World world;
  buildStoneFloor(world, 0, 0);
  buildStoneFloor(world, 1, 0);

  std::shared_ptr<PushObserverLiving> mobMove;
  std::shared_ptr<PushObserverLiving> mobDiscard;
  std::shared_ptr<PushObserverLiving> mobExplode;

  auto pusher = std::make_shared<PushObserverLiving>(
      std::function<void(World &, PushObserverLiving &)>{},
      [&](World &w, PushObserverLiving &) {
        const EntitySectionBucket *bucket =
            w.findEntitySectionBucket(mobMove->entitySection);
        assert(bucket != nullptr);

        // 1. Cross-section setPos keeps the already-applied push impulse.
        const std::uint64_t oldSec = mobMove->entitySection;
        mobMove->setPos(20.5, 64.0, 5.0);
        assert(mobMove->entitySection != oldSec);
        assert(mobMove->motionRevision == 1u);
        assert(mobMove->deltaMovement.x > 0.0);

        // 2. discard() keeps the already-applied push impulse.
        mobDiscard->discard();
        assert(mobDiscard->motionRevision == 1u);
        assert(mobDiscard->deltaMovement.x > 0.0);

        // 3. World::explode() sees the already-applied push impulse.
        w.explode(nullptr, {12.5, 65.0, 12.5}, 1.0f, false);
        assert(mobExplode->motionRevision == 1u);
        assert(mobExplode->deltaMovement.x > 0.0);
      });
  pusher->setPos(5.0, 64.0, 5.0);
  pusher->onGround = true;

  mobMove = std::make_shared<PushObserverLiving>();
  mobMove->setPos(5.2, 64.0, 5.0);
  mobMove->onGround = true;
  mobDiscard = std::make_shared<PushObserverLiving>();
  mobDiscard->setPos(5.25, 64.0, 5.0);
  mobDiscard->onGround = true;
  mobExplode = std::make_shared<PushObserverLiving>();
  mobExplode->setPos(5.3, 64.0, 5.0);
  mobExplode->onGround = true;

  world.addEntity(pusher);
  world.addEntity(mobMove);
  world.addEntity(mobDiscard);
  world.addEntity(mobExplode);

  world.tickEntities();
  if (const EntitySectionBucket *b =
          world.findEntitySectionBucket(pusher->entitySection)) {
    assertBucketInvariants(*b);
  }
  if (const EntitySectionBucket *b =
          world.findEntitySectionBucket(mobMove->entitySection)) {
    assertBucketInvariants(*b);
  }
}

void testRidingTogglesSimplePushTargetAndSlowPath() {
  World world;
  buildStoneFloor(world, 0, 0);

  auto mount = std::make_shared<PushObserverLiving>();
  mount->setPos(4.5, 64.0, 4.5);
  auto rider = std::make_shared<PushObserverLiving>();
  rider->setPos(4.7, 64.0, 4.5);
  auto bystander = std::make_shared<PushObserverLiving>();
  bystander->setPos(4.8, 64.0, 4.5);

  world.addEntity(mount);
  world.addEntity(rider);
  world.addEntity(bystander);

  const EntitySectionBucket *bucket =
      world.findEntitySectionBucket(mount->entitySection);
  assert(bucket != nullptr);
  assert(bucket->simplePushTarget.test(mount->entitySectionIndex));
  assert(bucket->simplePushTarget.test(rider->entitySectionIndex));
  assert(bucket->simplePushTarget.test(bystander->entitySectionIndex));
  assertBucketInvariants(*bucket);

  assert(rider->startRiding(*mount, true));
  assert(!bucket->simplePushTarget.test(mount->entitySectionIndex));
  assert(!bucket->simplePushTarget.test(rider->entitySectionIndex));
  assert(bucket->simplePushTarget.test(bystander->entitySectionIndex));
  assertBucketInvariants(*bucket);

  // Move rider onto same X/Z as mount, slightly offset so distance check would fire if unguarded.
  rider->setPos(4.6, 65.0, 4.5);
  mount->deltaMovement = {};
  rider->deltaMovement = {};
  bystander->deltaMovement = {};

  // Bystander (slow path for mount, since mount isVehicle) must NOT push mount,
  // and mount pushing must NOT push rider (same root vehicle), while bystander IS pushed.
  bystander->pushEntities(world);
  assert(mount->deltaMovement.x == 0.0 && mount->deltaMovement.z == 0.0);
  mount->deltaMovement = {};
  rider->deltaMovement = {};
  bystander->deltaMovement = {};
  mount->pushEntities(world);
  assert(mount->deltaMovement.x == 0.0 && mount->deltaMovement.z == 0.0);
  assert(rider->deltaMovement.x == 0.0 && rider->deltaMovement.z == 0.0);
  assert(bystander->deltaMovement.x > 0.0);

  // Dismounting restores simplePushTarget for both rider and mount immediately.
  rider->stopRiding();
  assert(bucket->simplePushTarget.test(mount->entitySectionIndex));
  assert(bucket->simplePushTarget.test(rider->entitySectionIndex));
  assertBucketInvariants(*bucket);

  mount->deltaMovement = {};
  rider->deltaMovement = {};
  mount->setPos(4.5, 64.0, 4.5);
  rider->setPos(4.7, 64.0, 4.5);
  mount->pushEntities(world);
  assert(mount->deltaMovement.x < 0.0);
  assert(rider->deltaMovement.x > 0.0);
}

void testHasBlockCollisionParity() {
  World world;
  world.loadChunk(0, 0);
  buildStoneFloor(world, 0, 0);

  // Full cube at (2, 64, 2), bottom slab at (4, 64, 2), top slab at (6, 64, 2),
  // oak_fence at (8, 64, 2) (oversized upward to y=65.5).
  world.setBlock({2, 64, 2}, defaultState("stone"), 0);
  world.setBlock({4, 64, 2}, defaultState("stone_slab").with("type", "bottom"), 0);
  world.setBlock({6, 64, 2}, defaultState("stone_slab").with("type", "top"), 0);
  world.setBlock({8, 64, 2}, defaultState("oak_fence"), 0);

  auto assertParity = [&](const Aabb &box, bool expectedCollide) {
    std::vector<ShapeBox> boxes;
    world.collectCollisionBoxes(box, boxes);
    const bool hasCol = world.hasBlockCollision(box);
    assert(hasCol == !boxes.empty());
    assert(hasCol == expectedCollide);
  };

  // Pure air above floor (y=64.0..65.8 -> does NOT touch y=63 floor).
  assertParity({1.2, 64.0, 1.2, 1.8, 65.8, 1.8}, false);
  // Touching top of floor with slight overlap below y=64.
  assertParity({1.2, 63.99, 1.2, 1.8, 65.79, 1.8}, true);
  // Full cube overlap vs adjacent air.
  assertParity({2.1, 64.1, 2.1, 2.9, 64.9, 2.9}, true);
  assertParity({3.0, 64.1, 2.1, 3.6, 64.9, 2.9}, false);
  // Bottom slab: lower half collides, upper half is empty.
  assertParity({4.1, 64.1, 2.1, 4.9, 64.4, 2.9}, true);
  assertParity({4.1, 64.5, 2.1, 4.9, 64.9, 2.9}, false);
  // Top slab: lower half empty, upper half collides.
  assertParity({6.1, 64.1, 2.1, 6.9, 64.5, 2.9}, false);
  assertParity({6.1, 64.6, 2.1, 6.9, 64.9, 2.9}, true);
  // y-1 fence: extends to y=65.5, so box at y=65.1..65.4 collides, y=65.5..66.0 does not.
  assertParity({8.2, 65.1, 2.2, 8.8, 65.4, 2.8}, true);
  assertParity({8.2, 65.5, 2.2, 8.8, 66.0, 2.8}, false);

  // A non-full shape with sub-epsilon penetration is not a sweep candidate.
  // Check both directions of the long-distance fallback and the shared sweep.
  for (const double extra : {2e-8, 2e-7}) {
    const double d = 0.25 + extra;
    const Aabb west{3.2, 64.1, 2.1, 3.75, 64.4, 2.9};
    const Aabb east{5.25, 64.1, 2.1, 5.8, 64.4, 2.9};
    assertParity(west.expandTowards({d, 0, 0}), extra > 1e-7);
    assertParity(east.expandTowards({-d, 0, 0}), extra > 1e-7);
    const double expected = extra > 1e-7 ? 0.25 : d;
    assert(world.collideBlocksOnAxis(0, west, d) == expected);
    assert(world.collideBlocksOnAxis(0, east, -d) == -expected);
    assertParity({1.1, 64.1, 2.1, 2.0 + extra, 64.4, 2.9}, true);
  }

  // Moving piston: active shell expands +-1 on all axes.
  world.rawSetBlock({10, 64, 2},
                    defaultState("moving_piston").with("facing", "east"));
  auto moving = std::make_shared<PistonMovingBlockEntity>(
      Pos{10, 64, 2}, defaultState("stone"), Direction::East, true, false,
      0.5f, 0.5f);
  world.setPistonEntity({10, 64, 2}, moving);
  // Moving east from x=10 with progress=0.5 occupies [9.5..10.5], wait:
  // extending east moves from 9->10 or 10->11 depending on source=false -> [9.5, 10.5] or [10.5, 11.5].
  // Check parity across all adjacent offsets around (10, 64, 2).
  for (int dx = -1; dx <= 1; ++dx) {
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dz = -1; dz <= 1; ++dz) {
        const Aabb probe{10.2 + dx * 0.5, 64.2 + dy * 0.5, 2.2 + dz * 0.5,
                         10.8 + dx * 0.5, 64.8 + dy * 0.5, 2.8 + dz * 0.5};
        std::vector<ShapeBox> boxes;
        world.collectCollisionBoxes(probe, boxes);
        assert(world.hasBlockCollision(probe) == !boxes.empty());
      }
    }
  }
  // Explicitly verify extending piston reaches into x in (10.5, 11.0) or (9.5, 10.0)
  // identically to collectCollisionBoxes.
  const Aabb eastProbe{10.6, 64.2, 2.2, 10.9, 64.8, 2.8};
  std::vector<ShapeBox> eastBoxes;
  world.collectCollisionBoxes(eastProbe, eastBoxes);
  assert(world.hasBlockCollision(eastProbe) == !eastBoxes.empty());
  assert(world.noCollision(eastProbe) == eastBoxes.empty());
}

void testStationaryInsideBlockEffectsAndGetOnPosParity() {
  World world;
  world.loadChunk(0, 0);
  buildStoneFloor(world, 0, 0);

  // 1. Stationary on solid ground in air -> zero false triggers.
  auto airProbe = std::make_shared<StepProbeEntity>();
  airProbe->setPos(2.5, 64.0, 2.5);
  airProbe->onGround = true;
  airProbe->fallDistance = 3.0;
  airProbe->remainingFireTicks = -20;
  world.addEntity(airProbe);
  airProbe->applyEffectsFromBlocks(world, {2.5, 64.0, 2.5}, {2.5, 64.0, 2.5});
  assert(airProbe->remainingFireTicks <= 0);
  assert(!airProbe->isInPowderSnow);
  assert(std::abs(airProbe->fallDistance - 3.0) < 1.0e-6);

  // 2. Stationary in fire -> ignites.
  world.setBlock({4, 64, 2}, defaultState("fire"), 0);
  auto fireProbe = std::make_shared<StepProbeEntity>();
  fireProbe->setPos(4.5, 64.0, 2.5);
  world.addEntity(fireProbe);
  fireProbe->applyEffectsFromBlocks(world, {4.5, 64.0, 2.5}, {4.5, 64.0, 2.5});
  assert(fireProbe->remainingFireTicks > 0);

  // 3. Stationary in cactus -> hurts living entity.
  world.setBlock({6, 64, 2}, defaultState("cactus"), 0);
  auto cactusMob = std::make_shared<PushProbeLiving>();
  cactusMob->setPos(6.5, 64.0, 2.5);
  world.addEntity(cactusMob);
  const float beforeHp = cactusMob->health();
  cactusMob->applyEffectsFromBlocks(world, {6.5, 64.0, 2.5}, {6.5, 64.0, 2.5});
  assert(cactusMob->health() < beforeHp);

  // 4. Stationary in cobweb -> resets fall distance (makeStuckInBlock).
  world.setBlock({8, 64, 2}, defaultState("cobweb"), 0);
  auto webProbe = std::make_shared<StepProbeEntity>();
  webProbe->setPos(8.5, 64.0, 2.5);
  webProbe->fallDistance = 5.0;
  world.addEntity(webProbe);
  webProbe->applyEffectsFromBlocks(world, {8.5, 64.0, 2.5}, {8.5, 64.0, 2.5});
  assert(webProbe->fallDistance == 0.0);

  // 5. Stationary in water -> applyEffectsFromBlocks extinguishes fire only
  //    (WaterFluid.java:87-90), while updateFluidInteraction resets fallDistance
  //    (Entity.java:1569-1570).
  world.setBlock({10, 64, 2}, defaultState("water"), 0);
  auto waterProbe = std::make_shared<StepProbeEntity>();
  waterProbe->setPos(10.5, 64.0, 2.5);
  waterProbe->igniteForTicks(60);
  waterProbe->fallDistance = 4.0;
  world.addEntity(waterProbe);
  waterProbe->applyEffectsFromBlocks(world, {10.5, 64.0, 2.5}, {10.5, 64.0, 2.5});
  assert(waterProbe->remainingFireTicks <= 0);
  assert(waterProbe->fallDistance == 4.0);
  waterProbe->updateFluidInteraction(world);
  assert(waterProbe->fallDistance == 0.0);

  // 6. Stationary on oak_pressure_plate -> powers plate.
  world.setBlock({12, 64, 2}, defaultState("oak_pressure_plate"), 0);
  auto plateProbe = std::make_shared<StepProbeEntity>();
  plateProbe->setPos(12.5, 64.0, 2.5);
  world.addEntity(plateProbe);
  plateProbe->applyEffectsFromBlocks(world, {12.5, 64.0, 2.5}, {12.5, 64.0, 2.5});
  assert(world.getBlock({12, 64, 2}).getView("powered") == "true");

  // 7. Entity::getOnPos parity for fence, wall, fence_gate, and regular block.
  world.setBlock({2, 64, 6}, defaultState("oak_fence"), 0);
  world.setBlock({4, 64, 6}, defaultState("cobblestone_wall"), 0);
  world.setBlock({6, 64, 6}, defaultState("oak_fence_gate"), 0);
  auto onPosProbe = std::make_shared<StepProbeEntity>();
  world.addEntity(onPosProbe);
  onPosProbe->onGround = true;

  onPosProbe->setPos(2.5, 65.5, 6.5);
  onPosProbe->mainSupportingBlockPos = Pos{2, 64, 6};
  assert(onPosProbe->getOnPos(world, 0.2f) == (Pos{2, 64, 6}));
  assert(onPosProbe->getOnPos(world, 1.0f) == (Pos{2, 64, 6}));

  onPosProbe->setPos(4.5, 65.5, 6.5);
  onPosProbe->mainSupportingBlockPos = Pos{4, 64, 6};
  assert(onPosProbe->getOnPos(world, 0.2f) == (Pos{4, 64, 6}));
  assert(onPosProbe->getOnPos(world, 1.0f) == (Pos{4, 64, 6}));

  onPosProbe->setPos(6.5, 65.5, 6.5);
  onPosProbe->mainSupportingBlockPos = Pos{6, 64, 6};
  assert(onPosProbe->getOnPos(world, 0.2f) == (Pos{6, 64, 6}));
  assert(onPosProbe->getOnPos(world, 1.0f) == (Pos{6, 64, 6}));

  onPosProbe->setPos(2.5, 64.0, 2.5);
  onPosProbe->mainSupportingBlockPos = Pos{2, 63, 2};
  assert(onPosProbe->getOnPos(world, 0.2f) == (Pos{2, 63, 2}));
  assert(onPosProbe->getOnPos(world, 1.0f) == (Pos{2, 63, 2}));
}

void testFluidFastPathsAndWaterloggedParity() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);
  // Build stone floor at y = 63 across chunk 0 and chunk 1 (section 3 has y=48..63, dry).
  for (int x = 0; x < 32; ++x)
    for (int z = 0; z < 16; ++z)
      world.setBlock({x, 63, z}, defaultState("stone"), 0);
  assert(world.sectionFluidCountForTest(0, 3, 0) == 0);
  assert(world.sectionFluidCountForTest(0, 4, 0) == 0);

  auto probe = std::make_shared<StepProbeEntity>();
  probe->setPos(5.5, 64.0, 5.5);
  world.addEntity(probe);

  // 1. Dry section fast-path: containsAnyLiquid == false, updateFluidInteraction == false
  assert(!world.containsAnyLiquid(probe->boundingBox()));
  assert(!probe->updateFluidInteraction(world));
  assert(!probe->isInWater());
  assert(!probe->isInLava());

  // 2. Dry waterlogged host (waterlogged=false) must NOT trigger fluid
  const BlockState dryTrapdoor =
      Blocks::OAK_TRAPDOOR.defaultState().with(PropertyKind::Waterlogged, 0);
  const BlockState wetTrapdoor =
      Blocks::OAK_TRAPDOOR.defaultState().with(PropertyKind::Waterlogged, 1);
  const BlockState drySlab =
      Blocks::STONE_SLAB.defaultState().with(PropertyKind::Waterlogged, 0);
  const BlockState wetSlab =
      Blocks::STONE_SLAB.defaultState().with(PropertyKind::Waterlogged, 1);

  world.setBlock({5, 64, 5}, dryTrapdoor, 0);
  world.setBlock({5, 65, 5}, drySlab, 0);
  assert(world.sectionFluidCountForTest(0, 4, 0) == 0);
  assert(!world.containsAnyLiquid(probe->boundingBox()));
  assert(!probe->updateFluidInteraction(world));
  assert(!probe->isInWater());

  // 3. Wet waterlogged host (waterlogged=true) MUST trigger both containsAnyLiquid & updateFluidInteraction
  world.setBlock({5, 64, 5}, wetTrapdoor, 0);
  assert(world.sectionFluidCountForTest(0, 4, 0) == 1);
  assert(world.containsAnyLiquid(probe->boundingBox()));
  assert(probe->updateFluidInteraction(world));
  assert(probe->isInWater());
  assert(probe->fluidHeight(false) > 0.5);

  world.setBlock({5, 64, 5}, dryTrapdoor, 0);
  world.setBlock({5, 65, 5}, wetSlab, 0);
  assert(world.containsAnyLiquid(probe->boundingBox()));
  assert(probe->updateFluidInteraction(world));
  assert(probe->isInWater());
  world.setBlock({5, 65, 5}, drySlab, 0);

  // 4. Lava interaction
  world.setBlock({8, 64, 8}, Blocks::LAVA.defaultState(), 0);
  probe->setPos(8.5, 64.0, 8.5);
  assert(world.containsAnyLiquid(probe->boundingBox()));
  assert(probe->updateFluidInteraction(world));
  assert(probe->isInLava());
  assert(probe->fluidHeight(true) > 0.5);

  // 5. Cross-section vertical boundary (y=63 in sec 3 is dry, y=64 in sec 4 has water)
  world.setBlock({12, 64, 12}, Blocks::WATER.defaultState(), 0);
  probe->setPos(12.5, 63.5, 12.5);
  assert(world.containsAnyLiquid(probe->boundingBox()));
  assert(probe->updateFluidInteraction(world));
  assert(probe->isInWater());

  // 6. Cross-chunk horizontal boundary (x=15.9 spans chunk (0,0) dry and chunk (1,0) lava)
  world.setBlock({16, 64, 4}, Blocks::LAVA.defaultState(), 0);
  probe->setPos(15.9, 64.0, 4.5);
  assert(world.containsAnyLiquid(probe->boundingBox()));
  assert(probe->updateFluidInteraction(world));
  assert(probe->isInLava());
}

void testSynchedEntityDataCachedMirrors() {
  // 1. Entity base mirrors via setters, no-op skipping, and direct entityData().set(...).
  StepProbeEntity ent;
  assert(!ent.isSilent());
  assert(!ent.isNoGravity());
  assert(ent.airSupply() == Entity::kTotalAirSupply);
  assert(ent.ticksFrozen() == 0);
  assert(ent.pose() == Pose::Standing);
  assert(!ent.isSprinting() && !ent.isSwimming() && !ent.isInvisible());

  const std::uint64_t r0 = ent.entityData().revision();
  // No-op writes must not bump revision.
  ent.setSilent(false);
  ent.setNoGravity(false);
  ent.setAirSupply(Entity::kTotalAirSupply);
  ent.setTicksFrozen(-3);
  ent.setPose(Pose::Standing);
  ent.setSprinting(false);
  assert(ent.entityData().revision() == r0);

  // Setters update cached mirrors and SynchedEntityData.
  ent.setSilent(true);
  ent.setNoGravity(true);
  ent.setAirSupply(123);
  ent.setTicksFrozen(45);
  ent.setPose(Pose::Crouching);
  ent.setSprinting(true);
  assert(ent.isSilent());
  assert(ent.isNoGravity());
  assert(ent.airSupply() == 123);
  assert(ent.ticksFrozen() == 45);
  assert(ent.pose() == Pose::Crouching);
  assert(ent.dimensions().height < 1.6f);
  assert(ent.isSprinting());

  // Direct entityData().set(...) must update cached mirrors via onSyncedDataUpdated.
  ent.entityData().set(Entity::kDataSilentId, false);
  ent.entityData().set(Entity::kDataNoGravityId, false);
  ent.entityData().set(Entity::kDataAirSupplyId, 77);
  ent.entityData().set(Entity::kDataTicksFrozenId, 12);
  ent.entityData().set(Entity::kDataPoseId, Pose::Standing);
  ent.entityData().set(Entity::kDataSharedFlagsId,
                       static_cast<std::int8_t>(1 << Entity::kFlagSwimming));
  assert(!ent.isSilent());
  assert(!ent.isNoGravity());
  assert(ent.airSupply() == 77);
  assert(ent.ticksFrozen() == 12);
  assert(ent.pose() == Pose::Standing);
  assert(ent.dimensions().height > 1.7f);
  assert(ent.isSwimming());
  assert(!ent.isSprinting());

  // 2. LivingEntity health mirror + no-op skip.
  auto living = std::make_shared<PushProbeLiving>();
  const float maxHp = living->maxHealth();
  assert(living->health() == maxHp);
  const std::uint64_t lr0 = living->entityData().revision();
  living->setHealth(maxHp + 10.0f); // clamps to maxHp == cachedHealth_ -> no-op
  assert(living->entityData().revision() == lr0);
  living->setHealth(9.5f);
  assert(living->health() == 9.5f);
  assert(living->entityData().get<float>(LivingEntity::kDataHealthId) == 9.5f);
  living->entityData().set(LivingEntity::kDataHealthId, 4.25f);
  assert(living->health() == 4.25f);

  // 3. Mob flags mirror (NoAI / LeftHanded / Aggressive) + no-op skip + direct entityData().set.
  auto mob = createMob("minecraft:zombie");
  assert(mob != nullptr);
  assert(!mob->isNoAi() && !mob->isLeftHanded() && !mob->isAggressive());
  const std::uint64_t mr0 = mob->entityData().revision();
  mob->setNoAi(false);
  mob->setLeftHanded(false);
  mob->setAggressive(false);
  assert(mob->entityData().revision() == mr0);

  mob->setNoAi(true);
  mob->setAggressive(true);
  assert(mob->isNoAi() && !mob->isLeftHanded() && mob->isAggressive());
  assert(mob->entityData().get<std::int8_t>(Mob::kDataMobFlagsId) ==
         (Mob::kMobFlagNoAi | Mob::kMobFlagAggressive));

  // syncDataFields() must not clobber flags or dirty revision when unchanged.
  const std::uint64_t mr1 = mob->entityData().revision();
  mob->syncDataFields();
  assert(mob->entityData().revision() == mr1);

  mob->entityData().set(Mob::kDataMobFlagsId, Mob::kMobFlagLeftHanded);
  assert(!mob->isNoAi() && mob->isLeftHanded() && !mob->isAggressive());
  mob->entityData().set(LivingEntity::kDataHealthId, 6.0f);
  assert(mob->health() == 6.0f);
}

void testNoCollisionSingleCellFastPathParity() {
  World world;
  world.loadChunk(0, 0);
  buildStoneFloor(world, 0, 0);

  // Full cube, bottom slab, top slab, oak_fence, cobblestone_wall.
  world.setBlock({2, 64, 2}, defaultState("stone"), 0);
  world.setBlock({4, 64, 2}, defaultState("stone_slab").with("type", "bottom"), 0);
  world.setBlock({6, 64, 2}, defaultState("stone_slab").with("type", "top"), 0);
  world.setBlock({8, 64, 2}, defaultState("oak_fence"), 0);
  world.setBlock({10, 64, 2}, defaultState("cobblestone_wall"), 0);
  // Fence at top build-height boundary (y = maxY - 1) whose shape extends to maxY + 0.5.
  world.setBlock({12, world.maxY() - 1, 2}, defaultState("oak_fence"), 0);

  auto assertParity = [&](const Aabb &box, bool expectedNoCol) {
    const bool noCol = world.noCollision(box);
    const bool hasCol = world.hasBlockCollision(box);
    assert(noCol == !hasCol);
    assert(noCol == expectedNoCol);
  };

  // Single-cell air above full cube (0.25^3 ItemEntity-sized box).
  assertParity({1.375, 64.1, 1.375, 1.625, 64.35, 1.625}, true);
  // Single-cell inside full cube.
  assertParity({2.375, 64.1, 2.375, 2.625, 64.35, 2.625}, false);
  // Single-cell inside bottom slab vs upper air half.
  assertParity({4.375, 64.1, 2.375, 4.625, 64.35, 2.625}, false);
  assertParity({4.375, 64.6, 2.375, 4.625, 64.85, 2.625}, true);
  // Single-cell inside top slab vs lower air half.
  assertParity({6.375, 64.1, 2.375, 6.625, 64.35, 2.625}, true);
  assertParity({6.375, 64.6, 2.375, 6.625, 64.85, 2.625}, false);
  // Single-cell air above oak_fence & wall (y=65.1..65.35 collides with y+1.5 oversized top, y=65.6..65.85 does not).
  assertParity({8.375, 65.1, 2.375, 8.625, 65.35, 2.625}, false);
  assertParity({8.375, 65.6, 2.375, 8.625, 65.85, 2.625}, true);
  assertParity({10.375, 65.1, 2.375, 10.625, 65.35, 2.625}, false);
  assertParity({10.375, 65.6, 2.375, 10.625, 65.85, 2.625}, true);
  // Build height boundaries: below minY, at minY, at maxY above oversized fence, above maxY+1.
  assertParity({1.375, world.minY() - 0.8, 1.375, 1.625, world.minY() - 0.5, 1.625}, true);
  assertParity({1.375, world.minY() + 0.1, 1.375, 1.625, world.minY() + 0.35, 1.625}, true);
  assertParity({12.375, world.maxY() + 0.1, 2.375, 12.625, world.maxY() + 0.35, 2.625}, false);
  assertParity({12.375, world.maxY() + 1.1, 2.375, 12.625, world.maxY() + 1.35, 2.625}, true);
  // Unloaded chunk returns true.
  assertParity({-10.625, 64.1, 2.375, -10.375, 64.35, 2.625}, true);

  // Moving piston fallback disables single-cell shortcut and still detects adjacent extension.
  world.rawSetBlock({14, 64, 2},
                    defaultState("moving_piston").with("facing", "east"));
  auto moving = std::make_shared<PistonMovingBlockEntity>(
      Pos{14, 64, 2}, defaultState("stone"), Direction::East, true, false,
      0.5f, 0.5f);
  world.setPistonEntity({14, 64, 2}, moving);
  const Aabb pistonProbe{14.6, 64.2, 2.2, 14.85, 64.45, 2.45};
  std::vector<ShapeBox> boxes;
  world.collectCollisionBoxes(pistonProbe, boxes);
  assert(world.noCollision(pistonProbe) == boxes.empty());
}

void testItemEntityVanilla261Parity() {
  // 1. getBlockPosBelowThatAffectsMyMovement uses getOnPos(0.999999f).
  World world;
  world.loadChunk(0, 0);
  buildStoneFloor(world, 0, 0);
  world.setBlock({2, 64, 2}, defaultState("white_carpet"), 0);
  world.setBlock({4, 64, 2}, defaultState("oak_fence"), 0);
  world.setBlock({6, 64, 2}, defaultState("cobblestone_wall"), 0);

  auto item = std::make_shared<ItemEntity>(
      world, Vec3{2.5, 64.0625, 2.5}, itemStack("minecraft:stone", 1), Vec3{});
  world.addEntity(item);
  item->onGround = true;
  item->mainSupportingBlockPos = Pos{2, 64, 2};
  // Carpet at y=64 -> 64.0625 - 0.999999f -> y=63 (underlying stone).
  assert(item->getBlockPosBelowThatAffectsMyMovement(world) == (Pos{2, 63, 2}));

  // Fence at y=64 (top 65.5): ItemEntity overrides offset to 0.999999f (>0.5f),
  // so 65.5 - 0.999999f = 64.500001 -> floor = 64.
  item->setPos(4.5, 65.5, 2.5);
  item->mainSupportingBlockPos = Pos{4, 64, 2};
  assert(item->getBlockPosBelowThatAffectsMyMovement(world) == (Pos{4, 64, 2}));

  // Wall at y=64 (top 65.5): tallSupport applies to walls regardless of yOffset.
  item->setPos(6.5, 65.5, 2.5);
  item->mainSupportingBlockPos = Pos{6, 64, 2};
  assert(item->getBlockPosBelowThatAffectsMyMovement(world) == (Pos{6, 64, 2}));

  // Normal stone at y=63: item at y=64.0 -> floor(64.0 - 0.999999f) = 63.
  item->setPos(8.5, 64.0, 2.5);
  item->mainSupportingBlockPos = Pos{8, 63, 2};
  assert(item->getBlockPosBelowThatAffectsMyMovement(world) == (Pos{8, 63, 2}));

  // 2. Stationary branch uses applyEffectsFromBlocksForLastMovements:
  // drop item onto a pressure plate / fire at (10, 64, 4); once resting onGround with
  // (tickCount + id) % 4 != 0, last movements still trigger inside-block effects.
  world.setBlock({10, 64, 4}, defaultState("oak_pressure_plate"), 0);
  auto plateItem = std::make_shared<ItemEntity>(
      world, Vec3{10.5, 64.5, 4.5}, itemStack("minecraft:stone", 1), Vec3{});
  world.addEntity(plateItem);
  for (int t = 0; t < 8; ++t)
    world.tick();
  assert(plateItem->onGround);
  assert(world.getBlock({10, 64, 4}).getView("powered") == "true");
  // Reset plate state while item stays stationary on a non-move tick ((tickCount + id) % 4 != 0),
  // then advance until a stationary branch tick fires applyEffectsFromBlocksForLastMovements.
  bool checkedStationaryTick = false;
  for (int t = 0; t < 4; ++t) {
    const int nextTickCount = plateItem->tickCount + 1;
    if ((nextTickCount + plateItem->id) % 4 != 0) {
      world.rawSetBlock({10, 64, 4}, defaultState("oak_pressure_plate"));
      world.tick();
      assert(world.getBlock({10, 64, 4}).getView("powered") == "true");
      checkedStationaryTick = true;
      break;
    }
    world.tick();
  }
  assert(checkedStationaryTick);

  // 3. Post-move updateFluidInteraction updates water state on the exact tick the item enters water.
  world.setBlock({12, 64, 6}, defaultState("water"), 0);
  auto splashItem = std::make_shared<ItemEntity>(
      world, Vec3{12.5, 65.1, 6.5}, itemStack("minecraft:stone", 1),
      Vec3{0.0, -0.5, 0.0});
  world.addEntity(splashItem);
  // Before tick: starts above water (y=65.1).
  assert(!splashItem->isInWater(world));
  world.tick();
  // After 1 tick: moved down into y=64 water, post-age updateFluidInteraction sets water state immediately.
  assert(splashItem->position.y < 65.0);
  assert(splashItem->isInWater());
  assert(splashItem->wasTouchingWater);
}

void testItemOverlapAndWaterFireOrder() {
  World world;
  world.loadChunk(0, 0);
  buildStoneFloor(world, 0, 0);
  auto makeItem = [&](Vec3 pos) {
    auto item = std::make_shared<ItemEntity>(
        world, pos, itemStack("minecraft:stone", 1), Vec3{});
    item->setNoGravity(true);
    world.addEntity(item);
    return item;
  };
  auto boat = std::make_shared<Boat>(world, Vec3{5.5, 64.0, 5.5});
  boat->setNoGravity(true);
  world.addEntity(boat);
  auto inside = makeItem({5.5, 64.05, 5.5});
  auto clear = makeItem({7.5, 64.05, 5.5});
  world.worldBorder().setCenter(8.0, 8.0);
  world.worldBorder().setSize(16.0);
  auto edge = makeItem({0.05, 66.2, 4.5});
  auto inner = makeItem({0.25, 66.2, 6.5});
  world.tick();
  assert(inside->noPhysics && inside->deltaMovement.lengthSqr() > 0.0);
  assert(edge->noPhysics && edge->deltaMovement.lengthSqr() > 0.0);
  assert(!clear->noPhysics && clear->deltaMovement.lengthSqr() == 0.0);
  assert(!inner->noPhysics && inner->deltaMovement.lengthSqr() == 0.0);

  auto burning = [&](int x, int fire, int health) {
    world.setBlock({x, 64, 9}, defaultState("water"), 0);
    auto item = makeItem({x + 0.5, 64.3, 9.5});
    item->remainingFireTicks = fire;
    item->health = health;
    return item;
  };
  auto fatal = burning(3, 100, 1);
  auto hit = burning(6, 100, 5);
  auto safe = burning(9, 99, 1);
  world.tick();
  assert(fatal->isRemoved());
  assert(hit->health == 4 && hit->remainingFireTicks <= 0);
  assert(!safe->isRemoved() && safe->health == 1 && safe->remainingFireTicks <= 0);
}

void testPerTypeSectionIndexAndAvoidEntityGoal() {
  World world;
  buildStoneFloor(world, 0, 0);
  buildStoneFloor(world, 1, 0);
  world.setDifficulty(Difficulty::Normal);
  world.rules.spawnMobs = false;
  // Disable entity cramming: NoAI mobs skip travel() in 26.1 and remain stacked.
  world.rules.maxEntityCramming = 0;

  // Spawn 80 Creepers + 2 Cats + 1 Ocelot interleaved in section (0, 4, 0)
  // to exercise >64 overflow BitPlanes, per-type insertion order, move across
  // sections, discard, tombstone reuse, and periodic compaction.
  std::vector<std::shared_ptr<Mob>> creepers;
  std::vector<Entity *> expectedFelines;
  for (int i = 0; i < 80; ++i) {
    auto c = createMob("minecraft:creeper");
    assert(c != nullptr);
    c->setPos(4.5 + (i % 4) * 0.5, 64.0, 4.5 + ((i / 4) % 4) * 0.5);
    c->onGround = true;
    c->setNoAi(true);
    world.addEntity(c);
    creepers.push_back(c);
    if (i == 10 || i == 70) {
      auto cat = createMob("minecraft:cat");
      assert(cat != nullptr);
      cat->setPos(5.0, 64.0, 5.0);
      cat->onGround = true;
      cat->setNoAi(true);
      world.addEntity(cat);
      expectedFelines.push_back(cat.get());
    }
    if (i == 40) {
      auto ocelot = createMob("minecraft:ocelot");
      assert(ocelot != nullptr);
      ocelot->setPos(5.2, 64.0, 5.2);
      ocelot->onGround = true;
      ocelot->setNoAi(true);
      world.addEntity(ocelot);
      expectedFelines.push_back(ocelot.get());
    }
  }

  const auto &storage = world.entitySectionStorage();
  assert(storage.totalOfType(static_cast<std::uint16_t>(EntityTypeId::Creeper)) ==
         80u);
  assert(storage.totalOfType(static_cast<std::uint16_t>(EntityTypeId::Cat)) ==
         2u);
  assert(storage.totalOfType(static_cast<std::uint16_t>(EntityTypeId::Ocelot)) ==
         1u);
  assert(storage.totalOfType(static_cast<std::uint16_t>(EntityTypeId::Wolf)) ==
         0u);

  const Aabb sec0Box{0.0, 63.0, 0.0, 16.0, 68.0, 16.0};
  const std::uint16_t wolfIds[] = {
      static_cast<std::uint16_t>(EntityTypeId::Wolf)};
  std::size_t wolfVisited = 0;
  world.forEachEntityOfTypes(sec0Box, wolfIds,
                             [&](Entity &) { ++wolfVisited; });
  assert(wolfVisited == 0u);

  const std::uint16_t felineIds[] = {
      static_cast<std::uint16_t>(EntityTypeId::Ocelot),
      static_cast<std::uint16_t>(EntityTypeId::Cat)};
  std::vector<Entity *> foundFelines;
  world.forEachEntityOfTypes(
      sec0Box, felineIds, [&](Entity &e) { foundFelines.push_back(&e); });
  assert(foundFelines == expectedFelines);

  // Move the Ocelot to section (1, 4, 0): section 0 must clear Ocelot bitmask
  // and keep a sorted tombstone TypePlane (no immediate erase/free), while world
  // total stays 1 and section 1 finds it.
  const EntitySectionBucket *b0 =
      world.findEntitySectionBucket(creepers.front()->entitySection);
  assert(b0 != nullptr);
  assertBucketInvariants(*b0);
  const std::size_t planesBeforeLeave = b0->typePlanes.size();
  assert(planesBeforeLeave == 3u); // Cat, Creeper, Ocelot (sorted by typeId)
  assert(!b0->hasDeadTypePlanes());

  Entity *ocelotPtr = expectedFelines[1];
  ocelotPtr->setPos(20.5, 64.0, 5.2);
  assert(!b0->hasType(static_cast<std::uint16_t>(EntityTypeId::Ocelot)));
  assert(b0->findTypePlane(static_cast<std::uint16_t>(EntityTypeId::Ocelot)) ==
         nullptr);
  assert(b0->hasType(static_cast<std::uint16_t>(EntityTypeId::Cat)));
  assert(b0->typePlanes.size() == planesBeforeLeave);
  assert(b0->hasDeadTypePlanes());
  assertBucketInvariants(*b0);
  assert(storage.totalOfType(static_cast<std::uint16_t>(EntityTypeId::Ocelot)) ==
         1u);
  foundFelines.clear();
  world.forEachEntityOfTypes(
      sec0Box, felineIds, [&](Entity &e) { foundFelines.push_back(&e); });
  assert(foundFelines.size() == 2u && foundFelines[0] == expectedFelines[0] &&
         foundFelines[1] == expectedFelines[2]);

  // Moving the Ocelot back into section 0 reuses its tombstone TypePlane in-place.
  ocelotPtr->setPos(5.2, 64.0, 5.2);
  assert(b0->hasType(static_cast<std::uint16_t>(EntityTypeId::Ocelot)));
  assert(b0->typePlanes.size() == planesBeforeLeave);
  assert(!b0->hasDeadTypePlanes());
  assertBucketInvariants(*b0);

  // Move Ocelot out again: 1 dead slot out of 83 (~1.2% < 10%) must NOT trigger
  // slot compaction during periodic cleanup, while the dead Ocelot TypePlane IS
  // purged cleanly.
  ocelotPtr->setPos(20.5, 64.0, 5.2);
  assert(b0->hasDeadTypePlanes());
  for (int t = 0; t < 115; ++t)
    world.tick();
  const EntitySectionBucket *b0AfterTypeCleanup =
      world.findEntitySectionBucket(creepers.front()->entitySection);
  assert(b0AfterTypeCleanup != nullptr);
  assert(!b0AfterTypeCleanup->hasDeadTypePlanes());
  assert(b0AfterTypeCleanup->typePlanes.size() == 2u);
  assert(b0AfterTypeCleanup->size() > b0AfterTypeCleanup->liveCount());
  assertBucketInvariants(*b0AfterTypeCleanup);

  // Discard 10 Creepers so dead slot ratio reaches >= 10% (still < 50%, so
  // eraseAt does not compact immediately), then periodic cleanup compacts slots.
  for (int i = 0; i < 10; ++i)
    creepers[static_cast<std::size_t>(i)]->discard();
  assert(b0AfterTypeCleanup->size() > b0AfterTypeCleanup->liveCount());
  for (int t = 0; t < 115; ++t)
    world.tick();
  const EntitySectionBucket *b0AfterSlotCleanup =
      world.findEntitySectionBucket(creepers[10]->entitySection);
  assert(b0AfterSlotCleanup != nullptr);
  assert(b0AfterSlotCleanup->size() == b0AfterSlotCleanup->liveCount());
  assert(b0AfterSlotCleanup->liveCount() == 72u);
  assertBucketInvariants(*b0AfterSlotCleanup);

  // Discard 40 more Creepers to force immediate eraseAt compaction across >64 -> <=64;
  // per-type planes for remaining 30 Creepers and both Cats must stay exact.
  for (int i = 10; i < 50; ++i)
    creepers[static_cast<std::size_t>(i)]->discard();
  assert(storage.totalOfType(static_cast<std::uint16_t>(EntityTypeId::Creeper)) ==
         30u);
  foundFelines.clear();
  world.forEachEntityOfTypes(
      sec0Box, felineIds, [&](Entity &e) { foundFelines.push_back(&e); });
  assert(foundFelines.size() == 2u && foundFelines[0] == expectedFelines[0] &&
         foundFelines[1] == expectedFelines[2]);

  // Behavioral check: a Creeper near a Cat still triggers AvoidEntityGoal
  // via the per-type index and moves away from the Cat.
  World fleeWorld;
  for (int cx = -1; cx <= 1; ++cx)
    for (int cz = -1; cz <= 1; ++cz)
      buildStoneFloor(fleeWorld, cx, cz);
  fleeWorld.setDifficulty(Difficulty::Normal);
  fleeWorld.rules.spawnMobs = false;
  auto creeper = createMob("minecraft:creeper");
  auto cat = createMob("minecraft:cat");
  creeper->setPos(6.5, 64.0, 6.5);
  creeper->onGround = true;
  cat->setPos(8.5, 64.0, 6.5);
  cat->onGround = true;
  cat->setNoAi(true);
  fleeWorld.addEntity(creeper);
  fleeWorld.addEntity(cat);
  const double startDist = std::sqrt(creeper->distanceToSqr(*cat));
  for (int t = 0; t < 40; ++t)
    fleeWorld.tick();
  assert(std::sqrt(creeper->distanceToSqr(*cat)) > startDist + 1.0);
}

void testVehicleNoGravityParity() {
  World world;
  world.loadChunk(0, 0);

  auto cartOld = std::make_shared<Minecart>(world, Vec3{4.5, 70.0, 4.5});
  cartOld->setNoGravity(true);
  world.addEntity(cartOld);

  auto boat = std::make_shared<Boat>(world, Vec3{8.5, 70.0, 4.5});
  boat->setNoGravity(true);
  world.addEntity(boat);

  for (int t = 0; t < 5; ++t)
    world.tick();
  assert(std::abs(cartOld->deltaMovement.y) < 1e-12);
  assert(std::abs(cartOld->position.y - 70.0) < 1e-12);
  assert(std::abs(boat->deltaMovement.y) < 1e-12);
  assert(std::abs(boat->position.y - 70.0) < 1e-12);

  world.minecartImprovements = true;
  auto cartNew = std::make_shared<Minecart>(world, Vec3{12.5, 70.0, 4.5});
  cartNew->setNoGravity(true);
  world.addEntity(cartNew);
  for (int t = 0; t < 5; ++t)
    world.tick();
  assert(std::abs(cartNew->deltaMovement.y) < 1e-12);
  assert(std::abs(cartNew->position.y - 70.0) < 1e-12);
}

void testMinecartOccupiedAndContainerSlowdownParity() {
  // 1. Occupied minecart 0.75 step + 0.997 drag matching golden_entities_26_1.json
  //    riding_mount_dismount (t=1: x=0.65, vx=0.1994; t=5: x=1.24551348, vx=0.19701795).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    buildStoneFloor(world, 1, 0);
    const BlockState ewRail = defaultState("rail").with("shape", "east_west");
    for (int x = 0; x <= 18; ++x)
      world.setBlock({x, 64, 0}, ewRail, 0);

    auto cart = std::make_shared<Minecart>(world, Vec3{0.5, 64.0625, 0.5});
    cart->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(cart);

    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setPos(0.5, 64.0, 2.5);
    villager->setNoAi(true);
    world.addEntity(villager);
    assert(villager->startRiding(*cart, true));

    world.tick();
    assert(std::abs(cart->position.x - 0.65) < 1e-9);
    assert(std::abs(cart->position.y - 64.0625) < 1e-9);
    assert(std::abs(cart->deltaMovement.x - 0.1994) < 1e-9);

    for (int t = 2; t <= 5; ++t)
      world.tick();
    assert(std::abs(cart->position.x - 1.24551347976215) < 1e-7);
    assert(std::abs(cart->deltaMovement.x - 0.19701794608095144) < 1e-7);
  }

  // 2. Chest minecart comparator-based slowdown (0.98F + (15 - signal) * 0.001F),
  //    plus pending LootTable guard (0.98F regardless of empty slots).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    const BlockState ewRail = defaultState("rail").with("shape", "east_west");
    for (int x = 1; x <= 10; ++x) {
      world.setBlock({x, 64, 4}, ewRail, 0);
      world.setBlock({x, 64, 8}, ewRail, 0);
      world.setBlock({x, 64, 12}, ewRail, 0);
    }

    auto emptyChest =
        std::make_shared<MinecartChest>(world, Vec3{2.5, 64.0625, 4.5});
    emptyChest->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(emptyChest);

    auto fullChest =
        std::make_shared<MinecartChest>(world, Vec3{2.5, 64.0625, 8.5});
    for (int slot = 0; slot < fullChest->containerSize(); ++slot)
      fullChest->setContainerItem(slot, itemStack("minecraft:stone", 64));
    fullChest->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(fullChest);

    auto lootChest =
        std::make_shared<MinecartChest>(world, Vec3{2.5, 64.0625, 12.5});
    lootChest->extraNbt = std::make_unique<nbt::Tag>(nbt::Tag::makeCompound());
    lootChest->extraNbt->put(
        "LootTable", nbt::Tag::makeString("minecraft:chests/abandoned_mineshaft"));
    lootChest->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(lootChest);

    world.tick();
    assert(std::abs(emptyChest->deltaMovement.x -
                    0.2 * static_cast<double>(0.995f)) < 1e-7);
    assert(std::abs(fullChest->deltaMovement.x -
                    0.2 * static_cast<double>(0.98f)) < 1e-7);
    assert(std::abs(lootChest->deltaMovement.x -
                    0.2 * static_cast<double>(0.98f)) < 1e-7);
  }
}

void testMinecartExperimentalMovementParity() {
  World world;
  world.minecartImprovements = true;
  buildStoneFloor(world, 0, 0);
  const BlockState ewRail = defaultState("rail").with("shape", "east_west");
  const BlockState nsRail = defaultState("rail").with("shape", "north_south");

  for (int x = 1; x <= 12; ++x) {
    world.setBlock({x, 64, 2}, ewRail, 0);
    world.setBlock({x, 64, 5}, ewRail, 0);
    world.setBlock({x, 64, 8}, ewRail, 0);
  }

  // Max speed cap: default 8 blocks/sec -> 0.4 blocks/tick (not 1.0).
  auto fastCart = std::make_shared<Minecart>(world, Vec3{2.5, 64.1, 2.5});
  fastCart->setDeltaMovement(0.8, 0.0, 0.0);
  world.addEntity(fastCart);

  // Empty experimental slowdown: 0.975.
  auto emptyCart = std::make_shared<Minecart>(world, Vec3{2.5, 64.1, 5.5});
  emptyCart->setDeltaMovement(0.2, 0.0, 0.0);
  world.addEntity(emptyCart);

  // Occupied experimental slowdown: 0.997.
  auto occupiedCart = std::make_shared<Minecart>(world, Vec3{2.5, 64.1, 8.5});
  occupiedCart->setDeltaMovement(0.2, 0.0, 0.0);
  world.addEntity(occupiedCart);
  auto rider = createMob(world, "minecraft:villager");
  assert(rider != nullptr);
  rider->setPos(2.5, 64.0, 8.5);
  rider->setNoAi(true);
  world.addEntity(rider);
  assert(rider->startRiding(*occupiedCart, true));

  // Curved rail turn with multi-rail step carryover.
  world.setBlock({2, 64, 12}, ewRail, 0);
  world.setBlock({3, 64, 12}, defaultState("rail").with("shape", "south_west"),
                 0);
  world.setBlock({3, 64, 13}, nsRail, 0);
  world.setBlock({3, 64, 14}, nsRail, 0);
  auto turnCart = std::make_shared<Minecart>(world, Vec3{2.8, 64.1, 12.5});
  turnCart->setDeltaMovement(0.35, 0.0, 0.0);
  world.addEntity(turnCart);

  // Slope launch from rest on ascending_west rail (backed by stone at {7,64,12}).
  world.rawSetBlock({7, 64, 12}, defaultState("stone"));
  world.rawSetBlock({8, 64, 12},
                    defaultState("rail").with("shape", "ascending_west"));
  world.rawSetBlock({9, 64, 12}, ewRail);
  auto slopeCart = std::make_shared<Minecart>(world, Vec3{8.5, 64.6, 12.5});
  world.addEntity(slopeCart);

  world.tick();
  assert(std::abs(fastCart->deltaMovement.x - 0.4) < 1e-6);
  assert(std::abs(fastCart->position.x - 2.9) < 1e-4);
  assert(std::abs(emptyCart->deltaMovement.x - 0.195) < 1e-6);
  assert(std::abs(occupiedCart->deltaMovement.x - 0.1994) < 1e-6);
  assert(turnCart->deltaMovement.z > 0.1);
  assert(slopeCart->deltaMovement.x > 0.005);
}

void testMinecartActivatorEjectionAutoBoardingFurnaceAndTnt() {
  // 1. Powered activator rail ejects villager from plain Minecart even when hurtTime > 0.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.setBlock({4, 63, 4}, defaultState("redstone_block"), 3);
    world.setBlock({4, 64, 4},
                   defaultState("activator_rail")
                       .with("shape", "east_west")
                       .with("powered", "true"),
                   3);
    auto cart = std::make_shared<Minecart>(world, Vec3{4.5, 64.0625, 4.5});
    cart->hurtTime = 5;
    world.addEntity(cart);
    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setPos(4.5, 64.0, 4.5);
    villager->setNoAi(true);
    world.addEntity(villager);
    assert(villager->startRiding(*cart, true));

    world.tick();
    assert(!cart->isVehicle());
    assert(!villager->isPassenger());
  }

  // 2. Empty moving rideable Minecart auto-boards villager and cod, excludes IronGolem.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    const BlockState ewRail = defaultState("rail").with("shape", "east_west");
    for (int x = 2; x <= 10; ++x) {
      world.setBlock({x, 64, 4}, ewRail, 0);
      world.setBlock({x, 64, 8}, ewRail, 0);
      world.setBlock({x, 64, 12}, ewRail, 0);
    }

    auto cartV = std::make_shared<Minecart>(world, Vec3{3.5, 64.0625, 4.5});
    cartV->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(cartV);
    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setPos(3.7, 64.0, 4.5);
    villager->setNoAi(true);
    world.addEntity(villager);

    auto cartG = std::make_shared<Minecart>(world, Vec3{3.5, 64.0625, 8.5});
    cartG->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(cartG);
    auto golem = createMob(world, "minecraft:iron_golem");
    assert(golem != nullptr);
    golem->setPos(3.7, 64.0, 8.5);
    golem->setNoAi(true);
    world.addEntity(golem);

    auto cartC = std::make_shared<Minecart>(world, Vec3{3.5, 64.0625, 12.5});
    cartC->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(cartC);
    auto cod = createMob(world, "minecraft:cod");
    assert(cod != nullptr);
    cod->setPos(3.7, 64.0, 12.5);
    cod->setNoAi(true);
    world.addEntity(cod);

    world.tick();
    assert(villager->isPassenger());
    assert(villager->getVehicle().get() == cartV.get());
    assert(!golem->isPassenger());
    assert(cod->isPassenger());
    assert(cod->getVehicle().get() == cartC.get());
  }

  // 3. Furnace minecart collision priority (* 0.95) and pushForce projection.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto furnace =
        std::make_shared<MinecartFurnace>(world, Vec3{5.0, 64.0625, 4.5});
    furnace->yaw = 0.0f;
    furnace->setDeltaMovement(0.2, 0.0, 0.0);
    auto normal = std::make_shared<Minecart>(world, Vec3{5.5, 64.0625, 4.5});
    normal->yaw = 0.0f;
    normal->setDeltaMovement(0.0, 0.0, 0.0);
    world.addEntity(furnace);
    world.addEntity(normal);

    furnace->push(*normal);
    assert(std::abs(furnace->deltaMovement.x - 0.19) < 1e-9);
    assert(normal->deltaMovement.x > 0.15);

    // Turning curve rotates stored pushForce onto current track motion.
    world.setBlock({8, 64, 8},
                   defaultState("rail").with("shape", "south_west"), 0);
    auto turning =
        std::make_shared<MinecartFurnace>(world, Vec3{8.4, 64.0625, 8.5});
    turning->fuel = 200;
    turning->pushForce = {0.2, 0.0, 0.0};
    turning->setDeltaMovement(0.15, 0.0, 0.15);
    world.addEntity(turning);
    world.tick();
    assert(turning->pushForce.z > 0.05);
  }

  // 4. TNT minecart hurtServer: explosion primes short fuse when unprimed;
  //    burning arrow explodes immediately using arrow speed.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto tntByBlast =
        std::make_shared<MinecartTNT>(world, Vec3{4.5, 64.0, 4.5});
    world.addEntity(tntByBlast);
    assert(!tntByBlast->isPrimed());
    assert(tntByBlast->hurtServer(
        world, DamageSource::fromKind(DamageKind::Explosion), 6.0f));
    assert(!tntByBlast->isRemoved());
    assert(tntByBlast->isPrimed());
    assert(tntByBlast->fuse >= 0 && tntByBlast->fuse < 40);

    auto tntByArrow =
        std::make_shared<MinecartTNT>(world, Vec3{10.5, 64.0, 4.5});
    world.addEntity(tntByArrow);
    auto arrow = std::make_shared<Arrow>();
    arrow->setPos(10.0, 64.5, 4.5);
    arrow->setDeltaMovement(2.0, 0.0, 0.0);
    arrow->igniteForTicks(100);
    world.addEntity(arrow);

    const std::uint64_t blastsBefore =
        world.diagnostics().explosionStats.explosions;
    const DamageSource arrowSrc =
        DamageSource::fromKind(DamageKind::Projectile, nullptr, arrow.get());
    assert(tntByArrow->hurtServer(world, arrowSrc, 2.0f));
    assert(tntByArrow->isRemoved());
    assert(world.diagnostics().explosionStats.explosions == blastsBefore + 1);
  }
}

void testBoatBuoyancyFrictionBubbleColumnPaddlesAndBoarding() {
  // 1. Multi-block land friction averaging across ice (0.98) and stone (0.6).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    for (int z = 3; z <= 5; ++z) {
      world.setBlock({4, 63, z}, defaultState("ice"), 0);
      world.setBlock({5, 63, z}, defaultState("stone"), 0);
    }
    auto boat = std::make_shared<Boat>(world, Vec3{5.0, 64.0, 4.5});
    boat->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(boat);
    world.tick();
    assert(boat->status() == AbstractBoat::Status::OnLand);
    const double expectedVx = 0.2 * static_cast<double>((0.98f + 0.6f) * 0.5f);
    assert(std::abs(boat->deltaMovement.x - expectedVx) < 1e-5);
  }

  // 2. 60-tick magma bubble column ejects passengers and pulls down on expiry,
  //    and leaving the column resets bubbleTime to 0.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    const BlockState magma = defaultState("magma_block");
    const BlockState dragBubble =
        Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                  std::uint8_t{1});
    for (int x = 2; x <= 6; ++x)
      for (int z = 2; z <= 6; ++z) {
        world.setBlock({x, 63, z}, magma, 0);
        world.setBlock({x, 64, z}, dragBubble, 0);
      }

    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.5, 4.5});
    world.addEntity(boat);
    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setPos(4.5, 64.5, 4.5);
    villager->setNoAi(true);
    world.addEntity(villager);
    assert(villager->startRiding(*boat, true));

    world.tick();
    assert(boat->bubbleTime == 59);
    assert(villager->isPassenger());

    for (int t = 2; t <= 59; ++t)
      world.tick();
    assert(boat->bubbleTime == 1);
    assert(villager->isPassenger());

    world.tick();
    assert(boat->bubbleTime == 0);
    assert(!boat->isVehicle());
    assert(!villager->isPassenger());
    assert(boat->deltaMovement.y < -0.5);

    // Leaving bubble column clears active bubbleTime timer.
    for (int x = 9; x <= 13; ++x)
      for (int z = 2; z <= 6; ++z)
        world.setBlock({x, 64, z}, defaultState("water"), 0);
    auto resetBoat = std::make_shared<Boat>(world, Vec3{4.5, 64.5, 4.5});
    world.addEntity(resetBoat);
    for (int t = 0; t < 10; ++t)
      world.tick();
    assert(resetBoat->bubbleTime == 50);
    resetBoat->setPos(11.5, 64.5, 4.5);
    world.tick();
    assert(resetBoat->bubbleTime == 0);
  }

  // 3. Upward soul-sand bubble column launches empty boat with +0.6 on tick 60.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    const BlockState soulSand = defaultState("soul_sand");
    const BlockState upBubble =
        Blocks::BUBBLE_COLUMN.defaultState().with(PropertyKind::Drag,
                                                  std::uint8_t{0});
    for (int x = 2; x <= 6; ++x)
      for (int z = 2; z <= 6; ++z) {
        world.setBlock({x, 63, z}, soulSand, 0);
        world.setBlock({x, 64, z}, upBubble, 0);
      }
    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.5, 4.5});
    world.addEntity(boat);
    for (int t = 0; t < 60; ++t)
      world.tick();
    assert(boat->bubbleTime == 0);
    assert(std::abs(boat->deltaMovement.y - 0.6) < 1e-5);
  }

  // 4. Boat preserves player paddle state across ticks and auto-boards empty boat collisions.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    for (int x = 1; x <= 5; ++x)
      for (int z = 1; z <= 5; ++z)
        world.setBlock({x, 64, z}, defaultState("water"), 0);

    auto boat = std::make_shared<Boat>(world, Vec3{3.5, 64.5, 3.5});
    world.addEntity(boat);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{3.5, 64.5, 3.5},
                                                 "BoatRower");
    world.addEntity(player);
    assert(player->startRiding(*boat, true));
    boat->setPaddleState(true, false);
    for (int t = 0; t < 3; ++t)
      world.tick();
    assert(boat->paddleLeft && !boat->paddleRight);

    player->stopRiding();
    world.tick();
    assert(!boat->paddleLeft && !boat->paddleRight);

    // Empty boat on land auto-boards nearby eligible villager.
    auto landBoat = std::make_shared<Boat>(world, Vec3{10.5, 64.0, 10.5});
    world.addEntity(landBoat);
    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setPos(10.9, 64.0, 10.5);
    villager->setNoAi(true);
    world.addEntity(villager);
    world.tick();
    assert(villager->isPassenger());
    assert(villager->getVehicle().get() == landBoat.get());
  }
}

void testTrackAStepUpWorldBorderAndFallResetClip() {
  // 1. A-P1-1: Flush-against-slab step-up & World::isStepUpFullyBlocked.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.setBlock({5, 64, 4},
                   defaultState("stone_slab").with("type", "bottom"), 0);
    // Entity (width 0.6) already flush against x = 5.0 (center x = 4.7).
    auto probe = std::make_shared<StepProbeEntity>();
    probe->setPos(4.7, 64.0, 4.5);
    probe->onGround = true;
    world.addEntity(probe);

    const Aabb flushBox = probe->boundingBox();
    assert(!world.isStepUpFullyBlocked(flushBox, 0.6f, Vec3{0.0, 0.0, 0.0}));
    // Diagonal step where X is blocked by a slab at (5,64,5) after shifting Z.
    world.setBlock({5, 64, 4}, defaultState("stone"), 0);
    world.setBlock({5, 65, 4}, defaultState("stone"), 0);
    world.setBlock({5, 66, 4}, defaultState("stone"), 0);
    world.setBlock({5, 64, 5},
                   defaultState("stone_slab").with("type", "bottom"), 0);
    assert(!world.isStepUpFullyBlocked(
        Aabb{4.2, 64.0, 4.3, 4.8, 65.8, 4.9}, 0.6f, Vec3{0.2, 0.0, 0.3}));

    // Restore bottom slab at (5, 64, 4) and verify Entity::move steps up cleanly
    // when starting completely flush at maxX == 5.0.
    world.setBlock({5, 64, 4},
                   defaultState("stone_slab").with("type", "bottom"), 0);
    world.setBlock({5, 65, 4}, airState(), 0);
    world.setBlock({5, 66, 4}, airState(), 0);
    probe->setPos(4.7, 64.0, 4.5);
    probe->onGround = true;
    probe->move(world, MoverType::Self, {0.3, 0.0, 0.0});
    assert(std::abs(probe->position.y - 64.5) < 1e-5);
    assert(probe->position.x > 4.95);
  }

  // 2. A-P1-2: World::collectWorldBorderCollisions & noCollision border gate.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.worldBorder().setCenter(8.0, 8.0);
    world.worldBorder().setSize(10.0); // [3.0, 13.0] x [3.0, 13.0]

    auto insideNear = std::make_shared<StepProbeEntity>();
    insideNear->setPos(12.5, 64.0, 8.0);
    world.addEntity(insideNear);

    std::vector<ShapeBox> borderBoxes;
    const Aabb crossingBox = insideNear->boundingBox().expandTowards({1.0, 0.0, 0.0});
    world.collectWorldBorderCollisions(insideNear.get(), crossingBox, borderBoxes);
    assert(borderBoxes.size() == 4u);
    assert(!world.noCollision(insideNear.get(), crossingBox));
    assert(world.noCollision(insideNear.get(), insideNear->boundingBox()));

    // Entity well inside border (distance >= bbMax * 2.0) emits no walls.
    auto insideFar = std::make_shared<StepProbeEntity>();
    insideFar->setPos(8.0, 64.0, 8.0);
    world.addEntity(insideFar);
    borderBoxes.clear();
    world.collectWorldBorderCollisions(insideFar.get(), insideFar->boundingBox(),
                                       borderBoxes);
    assert(borderBoxes.empty());

    // Entity far outside border emits no walls (can re-enter).
    auto outsideFar = std::make_shared<StepProbeEntity>();
    outsideFar->setPos(25.0, 64.0, 8.0);
    world.addEntity(outsideFar);
    borderBoxes.clear();
    world.collectWorldBorderCollisions(outsideFar.get(),
                                       outsideFar->boundingBox(), borderBoxes);
    assert(borderBoxes.empty());
  }

  // 3. A-P1-3: World::clipFallDamageResetting (FallDamageResetting tag, water,
  //    player portal rule, and ignoring ordinary solid blocks).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.setBlock({2, 65, 2}, defaultState("stone"), 0);
    world.setBlock({4, 65, 2}, defaultState("cobweb"), 0);
    world.setBlock({6, 65, 2}, defaultState("water"), 0);
    world.setBlock({8, 65, 2}, defaultState("end_portal"), 0);
    world.setBlock({10, 65, 2}, defaultState("nether_portal"), 0);

    auto player = std::make_shared<ServerPlayer>(world, Vec3{2.5, 68.0, 2.5}, "P");
    auto zombie = createMob(world, "minecraft:zombie");
    assert(zombie != nullptr);
    zombie->setPos(2.5, 68.0, 2.5);

    // Ordinary solid stone must NOT hit clipFallDamageResetting.
    assert(!world.clipFallDamageResetting({2.5, 67.0, 2.5}, {2.5, 64.0, 2.5},
                                          player.get())
                .hit);
    // Cobweb (minecraft:fall_damage_resetting) hits for any entity.
    const auto webHit = world.clipFallDamageResetting(
        {4.5, 67.0, 2.5}, {4.5, 64.0, 2.5}, zombie.get());
    assert(webHit.hit && webHit.pos == (Pos{4, 65, 2}));
    // Water hits for any entity.
    const auto waterHit = world.clipFallDamageResetting(
        {6.5, 67.0, 2.5}, {6.5, 64.0, 2.5}, zombie.get());
    assert(waterHit.hit && waterHit.pos == (Pos{6, 65, 2}));
    // End portal resets fall damage for players only.
    assert(world.clipFallDamageResetting({8.5, 67.0, 2.5}, {8.5, 64.0, 2.5},
                                         player.get())
               .hit);
    assert(!world.clipFallDamageResetting({8.5, 67.0, 2.5}, {8.5, 64.0, 2.5},
                                          zombie.get())
                .hit);
    // Nether portal resets fall damage for players ONLY when default delay == 0.
    world.rules.playersNetherPortalDefaultDelay = 80;
    assert(!world.clipFallDamageResetting({10.5, 67.0, 2.5}, {10.5, 64.0, 2.5},
                                          player.get())
                .hit);
    world.rules.playersNetherPortalDefaultDelay = 0;
    assert(world.clipFallDamageResetting({10.5, 67.0, 2.5}, {10.5, 64.0, 2.5},
                                         player.get())
               .hit);
    assert(!world.clipFallDamageResetting({10.5, 67.0, 2.5}, {10.5, 64.0, 2.5},
                                          zombie.get())
                .hit);
  }

  // 4. A-P2-2: World::findSupportingBlock equal-distance tie-breaker uses
  //    greater Vec3i::compareTo in (y, z, x) order.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto probe = std::make_shared<StepProbeEntity>();
    // Centered exactly at (5.0, 64.0, 5.0): equidistant to (4,63,4), (5,63,4),
    // (4,63,5), (5,63,5). Greater (y, z, x) is (5, 63, 5).
    probe->setPos(5.0, 64.0, 5.0);
    world.addEntity(probe);
    const Aabb supportBox{4.7, 63.99, 4.7, 5.3, 64.01, 5.3};
    const auto best4 = world.findSupportingBlock(*probe, supportBox);
    assert(best4.has_value() && *best4 == (Pos{5, 63, 5}));

    // Remove (5,63,5) and (4,63,4) so only (5,63,4) and (4,63,5) remain at
    // equal distance: z takes precedence over x -> (4, 63, 5) wins!
    world.setBlock({5, 63, 5}, airState(), 0);
    world.setBlock({4, 63, 4}, airState(), 0);
    const auto best2 = world.findSupportingBlock(*probe, supportBox);
    assert(best2.has_value() && *best2 == (Pos{4, 63, 5}));
  }
}

void testTrackACrammingTeamRulesAndSectionVisibility() {
  // 1. A-P1-11: Team collision rules filter both pushing and cramming count,
  //    and cramming damage occurs BEFORE push impulse application.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.rules.maxEntityCramming = 2;

    PlayerTeam *teamNever = world.scoreboard().addPlayerTeam("never_team");
    assert(teamNever != nullptr);
    teamNever->collisionRule = TeamCollisionRule::Never;

    PlayerTeam *teamPushOwn = world.scoreboard().addPlayerTeam("push_own_team");
    assert(teamPushOwn != nullptr);
    teamPushOwn->collisionRule = TeamCollisionRule::PushOwnTeam;

    PlayerTeam *teamPushOther =
        world.scoreboard().addPlayerTeam("push_other_team");
    assert(teamPushOther != nullptr);
    teamPushOther->collisionRule = TeamCollisionRule::PushOtherTeams;

    auto mobA = std::make_shared<PushObserverLiving>();
    auto mobB = std::make_shared<PushObserverLiving>();
    auto mobC = std::make_shared<PushObserverLiving>();
    mobA->setPos(4.5, 64.0, 4.5);
    mobB->setPos(4.65, 64.0, 4.5);
    mobC->setPos(4.65, 64.0, 4.5);
    world.addEntity(mobA);
    world.addEntity(mobB);
    world.addEntity(mobC);

    // CollisionRule::Never excludes from pushing AND cramming.
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*mobA),
                                              "never_team"));
    for (int i = 0; i < 32; ++i)
      mobA->pushEntities(world);
    assert(mobA->health() == mobA->maxHealth());
    assert(mobA->deltaMovement.lengthSqr() == 0.0);
    assert(mobB->deltaMovement.lengthSqr() == 0.0);

    // Vanilla EntitySelector.pushableBy: PushOwnTeam excludes same-team, allows other-team.
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*mobA),
                                              "push_own_team"));
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*mobB),
                                              "push_own_team"));
    assert(world.scoreboard().getPlayersTeam(entityScoreboardName(*mobC)) ==
           nullptr);
    mobA->deltaMovement = {};
    mobB->deltaMovement = {};
    mobC->deltaMovement = {};
    mobA->pushEntities(world);
    assert(mobB->deltaMovement.lengthSqr() == 0.0);
    assert(mobC->deltaMovement.x > 0.0);

    // Vanilla EntitySelector.pushableBy: PushOtherTeams excludes other-team, allows same-team.
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*mobA),
                                              "push_other_team"));
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*mobB),
                                              "push_other_team"));
    mobA->deltaMovement = {};
    mobB->deltaMovement = {};
    mobC->deltaMovement = {};
    mobA->pushEntities(world);
    assert(mobB->deltaMovement.x > 0.0);
    assert(mobC->deltaMovement.lengthSqr() == 0.0);

    // Cramming damage runs BEFORE push: a 1-HP mob killed by cramming does NOT
    // receive self push impulse after dying.
    assert(world.scoreboard().removePlayerFromTeam(entityScoreboardName(*mobA)));
    assert(world.scoreboard().removePlayerFromTeam(entityScoreboardName(*mobB)));
    mobA->setHealth(1.0f);
    mobA->deltaMovement = {};
    mobB->deltaMovement = {};
    mobC->deltaMovement = {};
    bool killed = false;
    for (int i = 0; i < 64 && !killed; ++i) {
      mobA->deltaMovement = {};
      mobA->pushEntities(world);
      if (mobA->isDeadOrDying())
        killed = true;
    }
    assert(killed);
    assert(mobA->deltaMovement.lengthSqr() == 0.0);
  }

  // 2. A-P1-25: Chunk tick visibility, despawn gating, and root/riding player exemption.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    buildStoneFloor(world, 10, 0);
    world.setDifficulty(Difficulty::Normal);

    auto player = std::make_shared<ServerPlayer>(world, Vec3{8.5, 64.0, 8.5}, "P");
    world.addEntity(player);
    auto farZombie = createMob(world, "minecraft:zombie");
    assert(farZombie != nullptr);
    farZombie->setPos(168.5, 64.0, 8.5); // > 128 blocks from player
    world.addEntity(farZombie);

    // Explicit Tracked visibility removes non-player mob from tickList so
    // checkDespawn does not run, while players stay in tickList.
    world.entitySectionManager().updateChunkVisibility(
        10, 0, EntitySectionVisibility::Tracked);
    assert(!world.entitySectionManager().tickList().contains(farZombie->id));
    world.tickEntities();
    assert(!farZombie->isRemoved());

    // Moving mob into a Ticking chunk re-adds it to tickList.
    world.entitySectionManager().updateChunkVisibility(
        0, 0, EntitySectionVisibility::Ticking);
    farZombie->setPos(8.5, 64.0, 8.5);
    assert(world.entitySectionManager().tickList().contains(farZombie->id));
    farZombie->setPos(168.5, 64.0, 8.5);
    assert(!world.entitySectionManager().tickList().contains(farZombie->id));

    // Managed entityTickPositionReady=false also gates checkDespawn for mobs,
    // while exempting root and riding ServerPlayers.
    world.entitySectionManager().clearChunkVisibility(10, 0);
    world.entitySectionManager().clearChunkVisibility(0, 0);
    world.observers().entityTickPositionReady = [](Pos p) {
      return (p.x >> 4) == 0 && (p.z >> 4) == 0;
    };
    world.tickEntities();
    assert(!farZombie->isRemoved());

    // Root player in non-ready chunk (10, 0) still ticks!
    player->setPos(168.5, 64.0, 8.5);
    const int rootTicksBefore = player->tickCount;
    world.tickEntities();
    assert(player->tickCount == rootTicksBefore + 1);

    // Riding player whose mount is in ready chunk (0, 0) but player position
    // is in non-ready chunk (10, 0) still ticks via tickPassengerEntity!
    auto boat = std::make_shared<Boat>(world, Vec3{8.5, 64.0, 8.5});
    world.addEntity(boat);
    assert(player->startRiding(*boat, true));
    player->setPos(168.5, 64.0, 8.5);
    const int rideTicksBefore = player->tickCount;
    world.tickEntities();
    assert(player->tickCount == rideTicksBefore + 1);
    player->stopRiding();

    // When chunk (10, 0) becomes entity-ticking ready, far zombie despawns.
    player->setPos(8.5, 64.0, 8.5);
    world.observers().entityTickPositionReady = [](Pos) { return true; };
    world.tickEntities();
    assert(farZombie->isRemoved());
  }
}

void testTrackAWindBurstExplosionExposureAndCodecPassengerSkip() {
  // 1. A-P1-28: Wind burst respects BLOCKS_WIND_CHARGE_EXPLOSIONS (bedrock/barrier)
  //    blast rays AND evaluates entity exposure BEFORE block onExplosionHit.
  {
    World world;
    buildStoneFloor(world, 0, 0);

    // 3x3 bedrock wall at x = 6 shielding lever at (7, 65, 5) from center (5.5, 65.5, 5.5).
    for (int y = 64; y <= 66; ++y)
      for (int z = 4; z <= 6; ++z)
        world.setBlock({6, y, z}, defaultState("bedrock"), 0);
    world.setBlock({8, 65, 5}, defaultState("stone"), 0);
    world.setBlock(
        {7, 65, 5},
        defaultState("lever").with("face", "wall").with("facing", "west"), 0);
    // Unobstructed lever on the opposite side at (4, 65, 5).
    world.setBlock({3, 65, 5}, defaultState("stone"), 0);
    world.setBlock(
        {4, 65, 5},
        defaultState("lever").with("face", "wall").with("facing", "east"), 0);

    world.explodeTriggerBlock(nullptr, {5.5, 65.5, 5.5}, 2.0f, 1.22f);
    assert(world.getBlock({7, 65, 5}).getView("powered") != "true");
    assert(world.getBlock({4, 65, 5}).getView("powered") == "true");

    // Entity exposure BEFORE block mutation: 3x3 closed top trapdoor sheet at y=65
    // blocks knockback to zombie at (5.5, 66.0, 5.5) on that same burst, while
    // the trapdoor itself is toggled open AFTER entity knockback.
    World world2;
    buildStoneFloor(world2, 0, 0);
    const BlockState closedTrapdoor = defaultState("oak_trapdoor")
                                          .with("half", "top")
                                          .with("open", "false");
    for (int x = 4; x <= 6; ++x)
      for (int z = 4; z <= 6; ++z)
        world2.setBlock({x, 65, z}, closedTrapdoor, 0);

    auto zombie = createMob(world2, "minecraft:zombie");
    assert(zombie != nullptr);
    zombie->setNoAi(true);
    zombie->setPos(5.5, 66.0, 5.5);
    world2.addEntity(zombie);

    world2.explodeTriggerBlock(nullptr, {5.5, 64.5, 5.5}, 2.0f, 1.22f);
    assert(zombie->deltaMovement.lengthSqr() == 0.0);
    assert(world2.getBlock({5, 65, 5}).getView("open") == "true");
  }

  // 2. A-P1-29: Target-aware explosion exposure around PowderSnow (leather boots vs barefoot).
  for (bool disableGrid : {false, true}) {
    World world;
    world.disableExplosionGrid = disableGrid;
    buildStoneFloor(world, 0, 0);
    for (int x = 4; x <= 6; ++x)
      for (int z = 4; z <= 6; ++z)
        world.setBlock({x, 65, z}, defaultState("powder_snow"), 0);

    auto booted =
        std::make_shared<ServerPlayer>(world, Vec3{5.5, 66.0, 5.5}, "Booted");
    booted->creative = false;
    booted->setItemSlot(EquipmentSlot::Feet,
                        itemStack("minecraft:leather_boots", 1));
    auto barefoot =
        std::make_shared<ServerPlayer>(world, Vec3{5.5, 66.0, 5.5}, "Barefoot");
    barefoot->creative = false;
    world.addEntity(booted);
    world.addEntity(barefoot);

    world.explode(nullptr, {5.5, 64.5, 5.5}, 2.0f, false, nullptr,
                  ExplosionInteraction::None);
    // Leather boots above powder snow treat it as full collision -> 0% exposure:
    // zero knockback and only the base +1.0 explosion formula damage.
    assert(booted->deltaMovement.lengthSqr() == 0.0);
    // Barefoot player above powder snow treats it as empty -> 100% exposure:
    // strong upward knockback and substantially higher blast damage.
    assert(barefoot->deltaMovement.y > 0.3);
    assert(booted->health() > barefoot->health() + 5.0f);
  }

  // 3. A-P2-7: Bad passenger skips only that child subtree, preserving valid root
  //    and valid sibling passengers.
  {
    World world;
    world.loadChunk(0, 0);
    auto makeBasicEntityTag = [](std::string id, double x, double y, double z) {
      nbt::Tag tag = nbt::Tag::makeCompound();
      tag.put("id", nbt::Tag::makeString(std::move(id)));
      tag.put("Pos",
              nbt::Tag::makeList(
                  6, {nbt::Tag::makeDouble(x), nbt::Tag::makeDouble(y),
                      nbt::Tag::makeDouble(z)}));
      return tag;
    };

    nbt::Tag boatTag = makeBasicEntityTag("minecraft:oak_boat", 4.5, 64.0, 4.5);
    nbt::Tag validFirst = makeBasicEntityTag("minecraft:zombie", 4.5, 64.0, 4.5);
    nbt::Tag badChild =
        makeBasicEntityTag("minecraft:nonexistent_passenger", 4.5, 64.0, 4.5);
    nbt::Tag nestedUnderBad =
        makeBasicEntityTag("minecraft:skeleton", 4.5, 64.0, 4.5);
    badChild.put("Passengers", nbt::Tag::makeList(10, {nestedUnderBad}));
    nbt::Tag validSecond = makeBasicEntityTag("minecraft:cow", 4.5, 64.0, 4.5);
    boatTag.put("Passengers",
                nbt::Tag::makeList(10, {validFirst, badChild, validSecond}));

    const auto decoded = entity_codec::decodeEntityNbt(world, boatTag);
    assert(decoded.status == entity_codec::DecodeStatus::Ok);
    assert(decoded.entity != nullptr);
    assert(decoded.entity->typeName() == "minecraft:oak_boat");
    const auto passengers = decoded.entity->getPassengers();
    assert(passengers.size() == 2u);
    assert(passengers[0]->typeName() == "minecraft:zombie");
    assert(passengers[1]->typeName() == "minecraft:cow");
    // Root + 2 valid siblings = 3 entities (bad child + its nested skeleton skipped).
    assert(decoded.entities.size() == 3u);
    assert(!decoded.detail.empty());
  }
}

class ExplosionHookProbeEntity final : public Entity {
public:
  ExplosionHookProbeEntity() : Entity("minecraft:armor_stand") {}
  bool ignoreTrigger = false;
  bool ignoreMob = false;
  mutable int ignoreCalls = 0;
  mutable ExplosionInteraction lastInteraction = ExplosionInteraction::None;
  mutable const Entity *lastIndirectSource = nullptr;
  int explosionHitCalls = 0;
  const Entity *lastDirectSource = nullptr;

  bool ignoreExplosion(World &world, ExplosionInteraction interaction,
                       const Entity *indirectSource) const override {
    (void)world;
    ++ignoreCalls;
    lastInteraction = interaction;
    lastIndirectSource = indirectSource;
    if (ignoreTrigger && interaction == ExplosionInteraction::Trigger)
      return true;
    if (ignoreMob && interaction == ExplosionInteraction::Mob)
      return true;
    return false;
  }

  void onExplosionHit(World &world, const Entity *directSource) override {
    (void)world;
    ++explosionHitCalls;
    lastDirectSource = directSource;
  }

  void tick(World &world) override { (void)world; }
};

void testBatch1Worker3TrackABAuditFixes() {
  // 1. Duplicate World::addEntity rejects already-registered / duplicate-UUID
  //    entities BEFORE mutating entity->id or tickList_ (prevents UAF).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto zombie = createMob(world, "minecraft:zombie");
    assert(zombie != nullptr);
    zombie->setPos(4.5, 64.0, 4.5);
    assert(world.addEntity(zombie) == zombie);
    const int origId = zombie->id;
    assert(origId > 0);
    assert(world.entitySectionManager().tickList().contains(origId));

    // Re-adding same live shared_ptr returns nullptr and preserves id/tickList_.
    assert(world.addEntity(zombie) == nullptr);
    assert(zombie->id == origId);
    assert(world.entities.size() == 1u);
    assert(world.entitySectionManager().tickList().contains(origId));

    // Adding a second entity with duplicate UUID returns nullptr without mutating either.
    auto dup = createMob(world, "minecraft:zombie");
    assert(dup != nullptr);
    dup->uuid = zombie->uuid;
    dup->setPos(5.5, 64.0, 5.5);
    assert(world.addEntity(dup) == nullptr);
    assert(dup->id == 0);
    assert(zombie->id == origId);
    assert(world.entities.size() == 1u);

    // Discarding and ticking sweeps cleanly without leaving dangling tickList_ entry.
    zombie->discard();
    assert(!world.entitySectionManager().tickList().contains(origId));
    world.tickEntities();
    assert(world.entities.empty());
  }

  // 2. Contextual block collision shapes (PowderSnow) across axis collision,
  //    step-up box collection, findSupportingBlock, and noCollision(entity, box).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.setBlock({4, 64, 4}, Blocks::POWDER_SNOW.defaultState(), 0);

    auto zombie = createMob(world, "minecraft:zombie");
    assert(zombie != nullptr);
    zombie->setPos(4.5, 65.0, 4.5);
    world.addEntity(zombie);

    const Aabb supportProbe =
        zombie->boundingBox().move(0.0, -0.05, 0.0);
    // Barefoot zombie sinks through powder snow.
    assert(std::abs(world.collideBlocksOnAxis(1, zombie->boundingBox(), -0.2,
                                              zombie.get()) -
                    (-0.2)) < 1.0e-9);
    assert(!world.findSupportingBlock(*zombie, supportProbe).has_value());
    assert(world.noCollision(zombie.get(), supportProbe));

    // Leather boots let the zombie stand on top of powder snow.
    zombie->setItemSlot(EquipmentSlot::Feet,
                        itemStack("minecraft:leather_boots", 1));
    assert(std::abs(world.collideBlocksOnAxis(1, zombie->boundingBox(), -0.2,
                                              zombie.get())) < 1.0e-9);
    const auto support = world.findSupportingBlock(*zombie, supportProbe);
    assert((support.has_value() && *support == Pos{4, 64, 4}));
    std::vector<ShapeBox> boxes;
    world.collectCollisionBoxes(supportProbe, boxes, zombie.get());
    assert(!boxes.empty());
    assert(!world.noCollision(zombie.get(), supportProbe));

    // Descending (shift key) lets even leather-booted entities sink into powder snow.
    zombie->setShiftKeyDown(true);
    assert(std::abs(world.collideBlocksOnAxis(1, zombie->boundingBox(), -0.2,
                                              zombie.get()) -
                    (-0.2)) < 1.0e-9);
    assert(world.noCollision(zombie.get(), supportProbe));
  }

  // 3. Hidden sections invisible to spatial queries & non-player passenger rideTick.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    buildStoneFloor(world, 2, 0);
    auto hiddenMob = createMob(world, "minecraft:zombie");
    assert(hiddenMob != nullptr);
    hiddenMob->setPos(36.5, 64.0, 4.5); // chunk (2, 0)
    world.addEntity(hiddenMob);

    world.entitySectionManager().updateChunkVisibility(
        2, 0, EntitySectionVisibility::Hidden);
    const Aabb queryBox = hiddenMob->boundingBox().inflate(1.0);
    assert(world.entitiesIn(queryBox).empty());
    int flagHits = 0;
    world.forEachEntityInFlags(
        queryBox, static_cast<std::uint8_t>(EntitySectionFlag::Pushable),
        [&](Entity &) { ++flagHits; });
    assert(flagHits == 0);
    int typeHits = 0;
    const std::array<std::uint16_t, 1> zTypes = {
        static_cast<std::uint16_t>(hiddenMob->type().protocolId)};
    world.forEachEntityOfTypes(queryBox, zTypes, [&](Entity &) { ++typeHits; });
    assert(typeHits == 0);

    // Push fast path also skips hidden self section.
    auto hiddenMob2 = createMob(world, "minecraft:zombie");
    assert(hiddenMob2 != nullptr);
    hiddenMob2->setPos(36.7, 64.0, 4.5);
    world.addEntity(hiddenMob2);
    double accX = 0.0, accZ = 0.0;
    bool anyPush = false;
    world.pushLivingEntities(*hiddenMob, hiddenMob->boundingBox(), true, true,
                             false, hiddenMob.get(), hiddenMob->position.x,
                             hiddenMob->position.z, accX, accZ, anyPush);
    assert(!anyPush);

    // Tracked visibility restores spatial query accessibility.
    world.entitySectionManager().updateChunkVisibility(
        2, 0, EntitySectionVisibility::Tracked);
    assert(world.entitiesIn(queryBox).size() == 2u);

    // Non-player passenger gated on tickList membership rather than extra
    // position-readiness check (ServerLevel.java:826-841).
    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5});
    world.addEntity(boat);
    auto rider = createMob(world, "minecraft:zombie");
    assert(rider != nullptr);
    rider->setPos(4.5, 64.0, 4.5);
    world.addEntity(rider);
    assert(rider->startRiding(*boat, true));
    world.entitySectionManager().updateChunkVisibility(
        0, 0, EntitySectionVisibility::Ticking);
    world.entitySectionManager().updateChunkVisibility(
        1, 0, EntitySectionVisibility::Ticking);
    world.observers().entityTickPositionReady = [](Pos p) {
      return (p.x >> 4) == 0 && (p.z >> 4) == 0;
    };
    // Place passenger in chunk (1, 0) while still in tickList_ and riding live boat in (0, 0).
    rider->setPos(20.5, 64.0, 4.5);
    assert(world.entitySectionManager().tickList().contains(rider->id));
    const int riderTicksBefore = rider->tickCount;
    world.tickEntities();
    assert(rider->tickCount == riderTicksBefore + 1);
  }

  // 4. Climbing exclusion from push/cramming & virtual vehicle push (Boat/Minecart).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.setBlock({5, 64, 4}, defaultState("stone"), 0);
    world.setBlock({5, 64, 5},
                   Blocks::LADDER.defaultState().with("facing", "south"), 0);
    world.rules.maxEntityCramming = 1;

    auto climber = createMob(world, "minecraft:zombie");
    auto stander = createMob(world, "minecraft:zombie");
    assert(climber != nullptr && stander != nullptr);
    climber->setPos(5.5, 64.0, 5.5);
    stander->setPos(6.05, 64.0, 5.5);
    world.addEntity(climber);
    world.addEntity(stander);
    assert(climber->onClimbable(world));
    assert(!stander->onClimbable(world));

    double accX = 0.0, accZ = 0.0;
    bool anyPush = false;
    world.pushLivingEntities(*stander, stander->boundingBox(), true, true,
                             false, stander.get(), stander->position.x,
                             stander->position.z, accX, accZ, anyPush);
    assert(!anyPush);
    assert(climber->deltaMovement.lengthSqr() == 0.0);

    // Virtual Boat::push hull-height gate: mob with minY > boat.minY is not pushed.
    World boatWorld;
    buildStoneFloor(boatWorld, 0, 0);
    auto boat = std::make_shared<Boat>(boatWorld, Vec3{6.0, 64.0, 6.0});
    boatWorld.addEntity(boat);
    auto aboveMob = createMob(boatWorld, "minecraft:zombie");
    assert(aboveMob != nullptr);
    aboveMob->setPos(6.3, 64.25, 6.0); // overlaps boat vertically, minY > boat.minY
    boatWorld.addEntity(aboveMob);
    double bAccX = 0.0, bAccZ = 0.0;
    bool bAny = false;
    boatWorld.pushLivingEntities(*aboveMob, aboveMob->boundingBox(), true, true,
                                 false, aboveMob.get(), aboveMob->position.x,
                                 aboveMob->position.z, bAccX, bAccZ, bAny);
    assert(!bAny);
    assert(boat->deltaMovement.lengthSqr() == 0.0);
    assert(aboveMob->deltaMovement.lengthSqr() == 0.0);

    // Virtual Minecart::push asymmetric physics: minecart gets 4x impulse of mob.
    World cartWorld;
    buildStoneFloor(cartWorld, 0, 0);
    auto cart = std::make_shared<Minecart>(cartWorld, Vec3{6.0, 64.0, 6.0});
    cartWorld.addEntity(cart);
    auto sideMob = createMob(cartWorld, "minecraft:zombie");
    assert(sideMob != nullptr);
    sideMob->setPos(6.4, 64.0, 6.0);
    cartWorld.addEntity(sideMob);
    double cAccX = 0.0, cAccZ = 0.0;
    bool cAny = false;
    cartWorld.pushLivingEntities(*sideMob, sideMob->boundingBox(), true, true,
                                 false, sideMob.get(), sideMob->position.x,
                                 sideMob->position.z, cAccX, cAccZ, cAny);
    assert(!cAny); // Minecart::push applies directly to sideMob->deltaMovement
    assert(cart->deltaMovement.x < -1.0e-4);
    assert(sideMob->deltaMovement.x > 1.0e-4);
    assert(std::abs(std::abs(cart->deltaMovement.x) -
                    4.0 * std::abs(sideMob->deltaMovement.x)) < 1.0e-9);
  }

  // 5. Explosion ignoreExplosion(world, interaction, indirectSource), redirectable
  //    projectile ownership transfer, and onExplosionHit callback.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{2.5, 64.0, 2.5}, "P");
    world.addEntity(player);
    auto windCharge = std::make_shared<WindCharge>();
    windCharge->setPos(5.5, 65.0, 5.5);
    windCharge->setOwner(player.get());
    world.addEntity(windCharge);

    auto ignoredProbe = std::make_shared<ExplosionHookProbeEntity>();
    ignoredProbe->ignoreTrigger = true;
    ignoredProbe->setPos(6.5, 65.0, 5.5);
    world.addEntity(ignoredProbe);

    auto hitProbe = std::make_shared<ExplosionHookProbeEntity>();
    hitProbe->setPos(4.5, 65.0, 5.5);
    world.addEntity(hitProbe);

    auto fireball = std::make_shared<LargeFireball>();
    fireball->setPos(5.5, 65.0, 6.5);
    world.addEntity(fireball);
    assert(fireball->getOwner(world) == nullptr);

    world.explodeTriggerBlock(windCharge.get(), {5.5, 65.0, 5.5}, 2.0f, 1.22f);
    assert(ignoredProbe->ignoreCalls == 1);
    assert(ignoredProbe->lastInteraction == ExplosionInteraction::Trigger);
    assert(ignoredProbe->lastIndirectSource == player.get());
    assert(ignoredProbe->explosionHitCalls == 0);
    assert(ignoredProbe->deltaMovement.lengthSqr() == 0.0);

    assert(hitProbe->explosionHitCalls == 1);
    assert(hitProbe->lastDirectSource == windCharge.get());
    assert(hitProbe->deltaMovement.lengthSqr() > 0.0);
    assert(fireball->getOwner(world) == player.get());

    // Normal explode forwards ExplosionInteraction::Mob and indirectSource.
    auto mob = createMob(world, "minecraft:creeper");
    assert(mob != nullptr);
    mob->setPos(8.5, 65.0, 5.5);
    world.addEntity(mob);
    auto mobProbe = std::make_shared<ExplosionHookProbeEntity>();
    mobProbe->ignoreMob = true;
    mobProbe->setPos(9.5, 65.0, 5.5);
    world.addEntity(mobProbe);
    world.explode(mob.get(), {8.5, 65.0, 5.5}, 2.0f, false, nullptr,
                  ExplosionInteraction::Mob);
    assert(mobProbe->lastInteraction == ExplosionInteraction::Mob);
    assert(mobProbe->lastIndirectSource == mob.get());
    assert(mobProbe->explosionHitCalls == 0);
  }

  // 6. World::clipEntity uses entry-face clipping (AABB.clip): starting inside
  //    the box and moving out returns std::nullopt; entering from outside hits.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto target = createMob(world, "minecraft:zombie");
    assert(target != nullptr);
    target->setPos(5.5, 64.0, 5.5);
    world.addEntity(target);

    const Aabb search{2.0, 63.0, 2.0, 9.0, 67.0, 9.0};
    // Segment starting strictly inside target box moving outward -> no hit.
    const auto outHit = world.clipEntity(nullptr, {5.5, 64.8, 5.5},
                                         {8.0, 64.8, 5.5}, search);
    assert(!outHit.has_value());
    // Segment starting outside target box entering it -> hits entry face.
    const auto inHit = world.clipEntity(nullptr, {3.0, 64.8, 5.5},
                                        {8.0, 64.8, 5.5}, search);
    assert(inHit.has_value());
    assert(inHit->entity == target.get());
    assert(inHit->location.x < 5.5);
  }

  // 7. World::clipBlockIncludingBorder and World::clipBlockAndSourceFluid.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.worldBorder().setCenter(0.0, 0.0);
    world.worldBorder().setSize(20.0); // [-10, 10]

    // Ray crossing out of border with no blocks hits clamped border wall.
    const BlockHitResult borderHit = world.clipBlockIncludingBorder(
        {5.0, 65.5, 0.5}, {15.0, 65.5, 0.5}, false, nullptr);
    assert(borderHit.hit);
    assert(borderHit.direction == Direction::East);
    assert(borderHit.location.x <= 10.0 && borderHit.location.x > 9.99);

    // Block inside border is hit before border.
    world.setBlock({8, 65, 0}, defaultState("stone"), 0);
    const BlockHitResult nearBlock = world.clipBlockIncludingBorder(
        {5.0, 65.5, 0.5}, {15.0, 65.5, 0.5}, false, nullptr);
    assert((nearBlock.hit && nearBlock.pos == Pos{8, 65, 0}));

    // Block beyond border is superseded by border hit.
    world.setBlock({8, 65, 0}, airState(), 0);
    world.setBlock({12, 65, 0}, defaultState("stone"), 0);
    const BlockHitResult farBlock = world.clipBlockIncludingBorder(
        {5.0, 65.5, 0.5}, {15.0, 65.5, 0.5}, false, nullptr);
    assert(farBlock.hit && farBlock.location.x <= 10.0);

    // clipBlockAndSourceFluid tests both block collision and source fluid shapes.
    world.setBlock({4, 65, 4}, Blocks::WATER.defaultState(), 0);
    const BlockHitResult fluidHit = world.clipBlockAndSourceFluid(
        {4.5, 67.5, 4.5}, {4.5, 64.5, 4.5});
    assert((fluidHit.hit && fluidHit.pos == Pos{4, 65, 4}));

    world.setBlock({4, 66, 4}, defaultState("stone"), 0);
    const BlockHitResult solidFirst = world.clipBlockAndSourceFluid(
        {4.5, 67.5, 4.5}, {4.5, 64.5, 4.5});
    assert((solidFirst.hit && solidFirst.pos == Pos{4, 66, 4}));
  }

  // 8. Player TNT ignition via flint_and_steel propagates owner to PrimedTnt.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.setBlock({4, 64, 4}, Blocks::TNT.defaultState(), 0);
    auto player =
        std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 2.5}, "Ign");
    world.addEntity(player);

    ItemStack flint = itemStack("minecraft:flint_and_steel", 1);
    ItemUseOnParams params;
    params.clickedPos = {4, 64, 4};
    params.clickedFace = Direction::Up;
    params.player = player.get();
    assert(flint.item() != nullptr);
    const ItemUseResult useRes = flint.item()->useOn(world, flint, params);
    assert(useRes.outcome == InteractionOutcome::Success);
    assert(world.getBlock({4, 64, 4}).isAir());
    PrimedTnt *primed = nullptr;
    for (const auto &ent : world.entities) {
      if (auto *t = dynamic_cast<PrimedTnt *>(ent.get()))
        primed = t;
    }
    assert(primed != nullptr);
    assert(primed->getOwner(world) == player.get());
  }

  // 9. Codec symmetry (occupied minecart with custom DisplayState/DisplayOffset,
  //    ownerless named TNT), wrong-type Passengers diagnostic propagation, and
  //    list-form text component CustomName.
  {
    World world;
    buildStoneFloor(world, 0, 0);

    // Occupied minecart with custom DisplayState & DisplayOffset.
    auto cart = std::make_shared<Minecart>(world, Vec3{4.5, 64.0, 4.5});
    cart->customDisplayBlock = defaultState("redstone_block");
    cart->displayOffset = 12;
    world.addEntity(cart);
    auto rider = createMob(world, "minecraft:zombie");
    assert(rider != nullptr);
    rider->setPos(4.5, 64.0, 4.5);
    world.addEntity(rider);
    assert(rider->startRiding(*cart, true));

    // Ownerless named + glowing + tagged PrimedTnt.
    auto tnt = std::make_shared<PrimedTnt>(world, Vec3{6.5, 64.0, 4.5});
    tnt->setCustomName(std::string("BoomBox"));
    tnt->setGlowingTag(true);
    tnt->setInvulnerable(true);
    tnt->commandTags.insert("special_tnt");
    world.addEntity(tnt);

    const auto snap = world.snapshotChunkItemEntities(0, 0);
    assert(!snap.hasUnsupported);
    assert(snap.records.size() == 2u);
    nbt::RootTag chunkRoot = entity_codec::emptyEntityRoot(0, 0);
    std::string patchErr;
    assert(entity_codec::patchEntitySequence(chunkRoot, snap.records, patchErr));
    const auto decodedChunk =
        entity_codec::decodeEntityChunk(entity_codec::encodeEntityChunk(chunkRoot));
    assert(decodedChunk.status == entity_codec::DecodeStatus::Ok);
    assert(decodedChunk.records.size() == 2u);
    for (const auto &rec : decodedChunk.records) {
      assert(std::holds_alternative<entity_codec::GeneralEntityData>(rec.payload));
    }

    World restoreWorld;
    buildStoneFloor(restoreWorld, 0, 0);
    bool restoredCart = false;
    bool restoredTnt = false;
    for (const auto &rec : decodedChunk.records) {
      const auto &gen = std::get<entity_codec::GeneralEntityData>(rec.payload);
      const auto mat = entity_codec::decodeEntityNbt(restoreWorld, gen.tag);
      assert(mat.status == entity_codec::DecodeStatus::Ok && mat.entity);
      if (auto *mc = dynamic_cast<Minecart *>(mat.entity.get())) {
        assert(mc->customDisplayBlock == defaultState("redstone_block"));
        assert(mc->displayOffset == 12);
        assert(mc->getPassengers().size() == 1u);
        restoredCart = true;
      } else if (auto *pt = dynamic_cast<PrimedTnt *>(mat.entity.get())) {
        assert(pt->customName() == std::optional<std::string>("BoomBox"));
        assert(pt->hasGlowingTag());
        assert(pt->isInvulnerable());
        assert(pt->commandTags.contains("special_tnt"));
        restoredTnt = true;
      }
    }
    assert(restoredCart && restoredTnt);

    // Wrong-type Passengers (TAG_String) treated as empty with non-fatal
    // diagnostic propagated through decodeGeneralEntityChunk.
    nbt::RootTag badPassRoot = entity_codec::emptyEntityRoot(0, 0);
    nbt::Tag boatTag = nbt::Tag::makeCompound();
    boatTag.put("id", nbt::Tag::makeString("minecraft:oak_boat"));
    boatTag.put("UUID", nbt::Tag::makeIntArray({71, 72, 73, 74}));
    boatTag.put("Pos", nbt::Tag::makeList(
                           6, {nbt::Tag::makeDouble(4.5),
                               nbt::Tag::makeDouble(64.0),
                               nbt::Tag::makeDouble(4.5)}));
    boatTag.put("Motion", nbt::Tag::makeList(
                              6, {nbt::Tag::makeDouble(0.0),
                                  nbt::Tag::makeDouble(0.0),
                                  nbt::Tag::makeDouble(0.0)}));
    boatTag.put("Rotation", nbt::Tag::makeList(
                                5, {nbt::Tag::makeFloat(0.0f),
                                    nbt::Tag::makeFloat(0.0f)}));
    boatTag.put("Passengers", nbt::Tag::makeString("not_a_list"));
    badPassRoot.value.get("Entities")->asList().push_back(std::move(boatTag));
    const auto genChunk = entity_codec::decodeGeneralEntityChunk(
        restoreWorld, nbt::writeRoot(badPassRoot));
    assert(genChunk.status == entity_codec::DecodeStatus::Ok);
    assert(genChunk.roots.size() == 1u);
    assert(genChunk.roots[0]->typeName() == "minecraft:oak_boat");
    assert(genChunk.roots[0]->getPassengers().empty());
    assert(!genChunk.detail.empty());

    // List-form text components (ComponentSerialization.java:74-81).
    const nbt::Tag emptyList = nbt::Tag::makeList(8);
    assert(!DataFixer::textComponentTagToString(emptyList).has_value());
    const nbt::Tag plainList = nbt::Tag::makeList(
        8, {nbt::Tag::makeString("Big "), nbt::Tag::makeString("Boss")});
    assert(DataFixer::textComponentTagToString(plainList) ==
           std::optional<std::string>("Big Boss"));
    nbt::Tag namedMobTag = nbt::Tag::makeCompound();
    namedMobTag.put("id", nbt::Tag::makeString("minecraft:zombie"));
    namedMobTag.put("UUID", nbt::Tag::makeIntArray({81, 82, 83, 84}));
    namedMobTag.put("Pos", nbt::Tag::makeList(
                               6, {nbt::Tag::makeDouble(4.5),
                                   nbt::Tag::makeDouble(64.0),
                                   nbt::Tag::makeDouble(4.5)}));
    namedMobTag.put("Motion", nbt::Tag::makeList(
                                  6, {nbt::Tag::makeDouble(0.0),
                                      nbt::Tag::makeDouble(0.0),
                                      nbt::Tag::makeDouble(0.0)}));
    namedMobTag.put("Rotation", nbt::Tag::makeList(
                                    5, {nbt::Tag::makeFloat(0.0f),
                                        nbt::Tag::makeFloat(0.0f)}));
    namedMobTag.put("CustomName", plainList);
    const auto namedMob =
        entity_codec::decodeEntityNbt(restoreWorld, namedMobTag);
    assert(namedMob.status == entity_codec::DecodeStatus::Ok && namedMob.entity);
    assert(namedMob.entity->customName() ==
           std::optional<std::string>("Big Boss"));
  }
}

void testBatch2Worker2VehicleAuditFixes() {
  // 1. A-P1-7 & B-P2-5: Dismount pose application (minecart + boat) and
  //    minecart above-vehicle ceiling fallback.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    const BlockState topSlab =
        defaultState("stone_slab").with("type", "top");

    // 1a. Minecart side dismount into 1.5-block headroom applies Pose::Crouching.
    world.setBlock({4, 64, 4}, defaultState("rail").with("shape", "east_west"),
                   0);
    for (int ox = -1; ox <= 1; ++ox) {
      for (int oz = -1; oz <= 1; ++oz) {
        if (ox == 0 && oz == 0)
          continue;
        world.setBlock({4 + ox, 65, 4 + oz}, topSlab, 0);
        world.setBlock({4 + ox, 66, 4 + oz}, defaultState("stone"), 0);
      }
    }
    auto cart = std::make_shared<Minecart>(world, Vec3{4.5, 64.0625, 4.5});
    cart->yaw = 0.0f;
    world.addEntity(cart);
    auto player = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0625, 4.5},
                                                 "DismountCart");
    world.addEntity(player);
    assert(player->pose() == Pose::Standing);
    const Vec3 sideLoc = cart->getDismountLocationForPassenger(world, *player);
    assert(std::abs(sideLoc.y - 64.0) < 1e-6);
    assert(player->pose() == Pose::Crouching);

    // 1b. Minecart ceiling fallback when all side offsets are blocked:
    //     cart maxY = 64.7625; ceiling at y = 66.0 leaves 1.2375 blocks ->
    //     only Pose::Swimming (0.6) fits.
    for (int ox = -1; ox <= 1; ++ox) {
      for (int oz = -1; oz <= 1; ++oz) {
        if (ox == 0 && oz == 0)
          continue;
        world.setBlock({4 + ox, 64, 4 + oz}, defaultState("stone"), 0);
        world.setBlock({4 + ox, 65, 4 + oz}, defaultState("stone"), 0);
        world.setBlock({4 + ox, 66, 4 + oz}, defaultState("stone"), 0);
      }
    }
    world.setBlock({4, 66, 4}, defaultState("stone"), 0);
    player->setPose(Pose::Standing);
    const Vec3 ceilingLoc =
        cart->getDismountLocationForPassenger(world, *player);
    assert(std::abs(ceilingLoc.x - 4.5) < 1e-6 &&
           std::abs(ceilingLoc.z - 4.5) < 1e-6 &&
           std::abs(ceilingLoc.y - cart->boundingBox().maxY) < 1e-6);
    assert(player->pose() == Pose::Swimming);

    // Higher ceiling (top slab at y = 66 -> ceiling y = 66.5, clearance 1.7375)
    // selects Pose::Crouching (1.5) over Standing (1.8).
    world.setBlock({4, 66, 4}, topSlab, 0);
    player->setPose(Pose::Standing);
    (void)cart->getDismountLocationForPassenger(world, *player);
    assert(player->pose() == Pose::Crouching);

    // 1c. Boat shore dismount into 1.5-block headroom applies Pose::Crouching.
    world.setBlock({10, 63, 10}, defaultState("water"), 0);
    world.setBlock({10, 64, 11}, defaultState("air"), 0);
    world.setBlock({10, 65, 11}, topSlab, 0);
    world.setBlock({10, 64, 12}, defaultState("air"), 0);
    world.setBlock({10, 65, 12}, topSlab, 0);
    auto boat = std::make_shared<Boat>(world, Vec3{10.5, 63.8, 10.9});
    world.addEntity(boat);
    player->setPose(Pose::Standing);
    player->yaw = 0.0f; // +Z onto shore
    const Vec3 boatLoc = boat->getDismountLocationForPassenger(world, *player);
    assert(boatLoc.z > 11.0);
    assert(player->pose() == Pose::Crouching);
  }

  // 2. B-P1-22: NewMinecartBehavior maxMinecartSpeed gamerule & first-iteration
  //    player rider input before powered-rail halt brake.
  {
    World world;
    world.minecartImprovements = true;
    world.rules.maxMinecartSpeed = 40; // 40 / 20 = 2.0 blocks/tick
    buildStoneFloor(world, 0, 0);
    buildStoneFloor(world, 1, 0);
    const BlockState ewRail = defaultState("rail").with("shape", "east_west");
    for (int x = 2; x <= 20; ++x)
      world.setBlock({x, 64, 4}, ewRail, 0);

    auto fastCart = std::make_shared<Minecart>(world, Vec3{3.5, 64.1, 4.5});
    fastCart->setDeltaMovement(1.5, 0.0, 0.0);
    world.addEntity(fastCart);
    world.tick();
    assert(fastCart->deltaMovement.x > 1.0 && fastCart->deltaMovement.x <= 2.0);

    // Lower maxMinecartSpeed to 4 (0.2 blocks/tick) -> clamps speed to <= 0.2.
    world.rules.maxMinecartSpeed = 4;
    world.tick();
    assert(fastCart->deltaMovement.x <= 0.200001);

    // Rider input on first iteration skips unpowered powered_rail halt brake.
    const BlockState unpoweredRail =
        defaultState("powered_rail")
            .with("shape", "east_west")
            .with("powered", "false");
    for (int x = 2; x <= 10; ++x)
      world.setBlock({x, 64, 8}, unpoweredRail, 0);
    world.rules.maxMinecartSpeed = 8;

    auto riddenCart = std::make_shared<Minecart>(world, Vec3{4.5, 64.1, 8.5});
    world.addEntity(riddenCart);
    auto rider = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.1, 8.5},
                                                "CartDriver");
    world.addEntity(rider);
    assert(rider->startRiding(*riddenCart, true));
    riddenCart->pendingRiderInput = {1.0, 0.0, 0.0};
    world.tick();
    assert(riddenCart->deltaMovement.x > 0.0005);

    // Clearing rider input lets the unpowered powered_rail halt the cart to 0.
    riddenCart->pendingRiderInput = {};
    world.tick();
    assert(riddenCart->deltaMovement.horizontalDistanceSqr() == 0.0);
  }

  // 3. B-P1-24: Minecart boards cod under NewMinecartBehavior too and honors
  //    scoreboard TeamCollisionRule::Never in both old & new behaviors.
  for (bool experimental : {false, true}) {
    World world;
    world.minecartImprovements = experimental;
    buildStoneFloor(world, 0, 0);
    const BlockState ewRail = defaultState("rail").with("shape", "east_west");
    for (int x = 2; x <= 10; ++x) {
      world.setBlock({x, 64, 4}, ewRail, 0);
      world.setBlock({x, 64, 8}, ewRail, 0);
    }

    PlayerTeam *noCollide = world.scoreboard().addPlayerTeam("no_cart_board");
    assert(noCollide != nullptr);
    noCollide->collisionRule = TeamCollisionRule::Never;

    auto cartCod = std::make_shared<Minecart>(world, Vec3{3.5, 64.1, 4.5});
    cartCod->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(cartCod);
    auto cod = createMob(world, "minecraft:cod");
    assert(cod != nullptr);
    cod->setPos(3.7, 64.0, 4.5);
    cod->setNoAi(true);
    world.addEntity(cod);

    auto cartTeam = std::make_shared<Minecart>(world, Vec3{3.5, 64.1, 8.5});
    cartTeam->setDeltaMovement(0.2, 0.0, 0.0);
    world.addEntity(cartTeam);
    auto teamMob = createMob(world, "minecraft:villager");
    assert(teamMob != nullptr);
    teamMob->setPos(3.7, 64.0, 8.5);
    teamMob->setNoAi(true);
    world.addEntity(teamMob);
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*teamMob),
                                              "no_cart_board"));

    world.tick();
    assert(cod->isPassenger() && cod->getVehicle().get() == cartCod.get());
    assert(!teamMob->isPassenger());
  }

  // 4. B-P1-26: MinecartTNT retains ignition DamageSource & causingEntity
  //    through the live fuse even after the causing entity is removed.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto tntCart = std::make_shared<MinecartTNT>(world, Vec3{4.5, 64.0, 4.5});
    world.addEntity(tntCart);

    auto igniter = createMob(world, "minecraft:skeleton");
    assert(igniter != nullptr);
    igniter->setPos(8.5, 64.0, 4.5);
    igniter->setNoAi(true);
    world.addEntity(igniter);
    const Entity *igniterRaw = igniter.get();

    const DamageSource fireSrc =
        DamageSource::fromKind(DamageKind::Fire, igniter.get(), igniter.get());
    assert(tntCart->hurtServer(world, fireSrc, 2.0f));
    assert(tntCart->isPrimed());
    assert(tntCart->ignitionSource() != nullptr);
    assert(tntCart->ignitionSource()->causingEntity == igniterRaw);

    // NBT save must NOT persist ignitionSource (matches MinecartTNT.java:192-210).
    nbt::Tag saved = nbt::Tag::makeCompound();
    tntCart->addAdditionalSaveData(saved);
    assert(saved.get("ignitionSource") == nullptr &&
           saved.get("IgnitionSource") == nullptr);

    // Discard igniter and drop caller reference so only MinecartTNT keeps it alive.
    igniter->discard();
    igniter.reset();
    world.tick(); // purges discarded igniter from World

    auto victim =
        std::make_shared<ServerPlayer>(world, Vec3{5.0, 64.0, 4.5}, "Victim");
    victim->creative = false;
    victim->setHealth(1.0f);
    const Entity *observedKiller = nullptr;
    victim->onDied = [&](const DamageSource &src) {
      observedKiller = src.causingEntity;
    };
    world.addEntity(victim);

    tntCart->fuse = 1;
    world.tick(); // decrements 1 -> 0
    world.tick(); // fuse == 0 -> explodes
    assert(tntCart->isRemoved());
    assert(observedKiller == igniterRaw);
  }

  // 5. B-P1-27: MinecartSpawner failed decode resets delay without fallback
  //    entity, and SpawnData.equipment equips spawned mobs.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    world.difficulty = Difficulty::Normal;
    auto player = std::make_shared<ServerPlayer>(world, Vec3{6.5, 64.0, 4.5},
                                                 "SpawnerWatcher");
    world.addEntity(player);

    // 5a. Corrupt entity payload resets delay and spawns nothing.
    auto badSpawner =
        std::make_shared<MinecartSpawnerEntity>(world, Vec3{4.5, 64.0, 4.5});
    badSpawner->spawnDelay = 0;
    badSpawner->minSpawnDelay = 120;
    badSpawner->maxSpawnDelay = 120;
    badSpawner->spawnCount = 1;
    nbt::Tag badEntity = nbt::Tag::makeCompound();
    badEntity.put("id", nbt::Tag::makeString("minecraft:zombie"));
    badEntity.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(4.5),
                                                nbt::Tag::makeDouble(65.0),
                                                nbt::Tag::makeDouble(4.5)}));
    badEntity.put("UUID", nbt::Tag::makeIntArray({1, 2})); // corrupt IntArray[2]
    nbt::Tag badRules = nbt::Tag::makeCompound();
    badRules.put("block_light_limit",
                 nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                        nbt::Tag::makeInt(15)}));
    badRules.put("sky_light_limit",
                 nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                        nbt::Tag::makeInt(15)}));
    nbt::Tag badData = nbt::Tag::makeCompound();
    badData.put("entity", std::move(badEntity));
    badData.put("custom_spawn_rules", std::move(badRules));
    badSpawner->spawnData = std::move(badData);
    world.addEntity(badSpawner);

    const std::size_t countBefore = world.entities.size();
    world.tick();
    assert(badSpawner->spawnDelay == 120);
    assert(world.entities.size() == countBefore);
    badSpawner->discard();
    world.tick();

    // 5b. SpawnData.equipment applies loot table items and slot_drop_chances.
    auto equipLootReg = std::make_shared<LootTableRegistry>();
    std::string lootErr;
    const bool loadedLoot = equipLootReg->loadSingleJson(
        "minecraft:test/spawner_cart_equip",
        R"({
          "pools": [
            { "rolls": 1, "entries": [{ "type": "minecraft:item", "name": "minecraft:iron_sword" }] },
            { "rolls": 1, "entries": [{ "type": "minecraft:item", "name": "minecraft:iron_helmet" }] }
          ]
        })",
        lootErr);
    assert(loadedLoot);
    world.setLootTables(equipLootReg);

    auto eqSpawner =
        std::make_shared<MinecartSpawnerEntity>(world, Vec3{4.5, 64.0, 4.5});
    eqSpawner->spawnDelay = 0;
    eqSpawner->minSpawnDelay = 200;
    eqSpawner->maxSpawnDelay = 200;
    eqSpawner->spawnCount = 1;
    nbt::Tag eqEntity = nbt::Tag::makeCompound();
    eqEntity.put("id", nbt::Tag::makeString("minecraft:zombie"));
    eqEntity.put("Pos", nbt::Tag::makeList(6, {nbt::Tag::makeDouble(4.5),
                                               nbt::Tag::makeDouble(65.0),
                                               nbt::Tag::makeDouble(4.5)}));
    nbt::Tag eqRules = nbt::Tag::makeCompound();
    eqRules.put("block_light_limit",
                nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                       nbt::Tag::makeInt(15)}));
    eqRules.put("sky_light_limit",
                nbt::Tag::makeList(3, {nbt::Tag::makeInt(0),
                                       nbt::Tag::makeInt(15)}));
    nbt::Tag chances = nbt::Tag::makeCompound();
    chances.put("mainhand", nbt::Tag::makeFloat(0.5f));
    chances.put("head", nbt::Tag::makeFloat(1.0f));
    nbt::Tag eqTable = nbt::Tag::makeCompound();
    eqTable.put("loot_table",
                nbt::Tag::makeString("minecraft:test/spawner_cart_equip"));
    eqTable.put("slot_drop_chances", std::move(chances));
    nbt::Tag eqData = nbt::Tag::makeCompound();
    eqData.put("entity", std::move(eqEntity));
    eqData.put("custom_spawn_rules", std::move(eqRules));
    eqData.put("equipment", std::move(eqTable));
    eqSpawner->spawnData = std::move(eqData);
    world.addEntity(eqSpawner);

    world.tick();
    Mob *spawnedZombie = nullptr;
    for (const auto &ent : world.entities) {
      if (ent && ent->typeName() == "minecraft:zombie") {
        spawnedZombie = dynamic_cast<Mob *>(ent.get());
        break;
      }
    }
    assert(spawnedZombie != nullptr);
    assert(spawnedZombie->getItemBySlot(EquipmentSlot::MainHand)
               .is(Items::IRON_SWORD));
    assert(spawnedZombie->getItemBySlot(EquipmentSlot::Head)
               .is(Items::IRON_HELMET));
    assert(std::abs(spawnedZombie->dropChance(EquipmentSlot::MainHand) - 0.5f) <
           1e-5f);
    assert(std::abs(spawnedZombie->dropChance(EquipmentSlot::Head) - 1.0f) <
           1e-5f);
  }

  // 6. B-P1-30: AbstractBoat local authority & team-aware collision boarding.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto playerBoat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5});
    world.addEntity(playerBoat);
    auto driver = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5},
                                                 "BoatCaptain");
    world.addEntity(driver);
    assert(driver->startRiding(*playerBoat, true));
    assert(!playerBoat->isLocalInstanceAuthoritative());
    playerBoat->setDeltaMovement(0.3, 0.0, 0.0);
    playerBoat->inputUp = true;
    playerBoat->setPaddleState(true, false);
    const Vec3 beforePos = playerBoat->position;
    world.tick();
    assert(std::abs(playerBoat->position.x - beforePos.x) < 1e-9);
    assert(playerBoat->deltaMovement.lengthSqr() == 0.0);
    assert(playerBoat->paddleLeft && !playerBoat->paddleRight);

    // Empty boat IS locally authoritative and moves server-side.
    auto emptyBoat = std::make_shared<Boat>(world, Vec3{10.5, 64.0, 4.5});
    world.addEntity(emptyBoat);
    assert(emptyBoat->isLocalInstanceAuthoritative());
    emptyBoat->setDeltaMovement(0.25, 0.0, 0.0);
    world.tick();
    assert(emptyBoat->position.x > 10.55);

    // TeamCollisionRule::Never prevents boat auto-boarding.
    PlayerTeam *noBoatTeam = world.scoreboard().addPlayerTeam("no_boat_board");
    assert(noBoatTeam != nullptr);
    noBoatTeam->collisionRule = TeamCollisionRule::Never;
    auto boardBoat = std::make_shared<Boat>(world, Vec3{10.5, 64.0, 10.5});
    world.addEntity(boardBoat);
    auto villager = createMob(world, "minecraft:villager");
    assert(villager != nullptr);
    villager->setPos(10.8, 64.0, 10.5);
    villager->setNoAi(true);
    world.addEntity(villager);
    assert(world.scoreboard().addPlayerToTeam(entityScoreboardName(*villager),
                                              "no_boat_board"));
    world.tick();
    assert(!villager->isPassenger());

    assert(world.scoreboard().removePlayerFromTeam(
        entityScoreboardName(*villager)));
    world.tick();
    assert(villager->isPassenger() &&
           villager->getVehicle().get() == boardBoat.get());
  }

  // 7. N-P1-7: MinecartHopper sided extraction through Direction::Down
  //    (furnace extracts slot 2 output & slot 1 buckets only, never slot 0 input;
  //     preserves value-copy rollback when cart is full).
  {
    World world;
    buildStoneFloor(world, 0, 0);
    const Pos furnacePos{4, 65, 4};
    world.setBlock(furnacePos, defaultState("furnace"), 3);
    auto furnace = furnaceEntityAt(world, furnacePos);
    assert(furnace != nullptr);
    furnace->setItem(0, itemStack("minecraft:diamond", 4));
    furnace->setItem(1, itemStack("minecraft:coal", 4));
    furnace->setItem(2, itemStack("minecraft:iron_ingot", 1));

    auto hopperCart =
        std::make_shared<MinecartHopper>(world, Vec3{4.5, 64.0, 4.5});
    world.addEntity(hopperCart);

    // Tick 1: extracts output slot 2 (iron_ingot).
    world.tick();
    assert(hopperCart->getContainerItem(0).is(Items::IRON_INGOT));
    assert(furnace->getItem(2).empty());
    assert(furnace->getItem(0).count == 4);
    assert(furnace->getItem(1).count == 4);

    // Tick 2: slot 2 empty, slot 1 is coal (not bucket), slot 0 is raw input ->
    // extracts NOTHING.
    world.tick();
    assert(furnace->getItem(0).count == 4);
    assert(furnace->getItem(1).count == 4);
    assert(hopperCart->getContainerItem(1).empty());

    // Put empty bucket in fuel slot 1 -> Tick 3 extracts it.
    furnace->setItem(1, itemStack("minecraft:bucket", 1));
    world.tick();
    assert(furnace->getItem(1).empty());
    assert(hopperCart->getContainerItem(1).is(Items::BUCKET));

    // Full hopper cart rolls back cleanly on remainder.
    for (int s = 0; s < hopperCart->containerSize(); ++s) {
      hopperCart->setContainerItem(s, itemStack("minecraft:stone", 64));
    }
    furnace->setItem(2, itemStack("minecraft:iron_ingot", 2));
    world.tick();
    assert(furnace->getItem(2).is(Items::IRON_INGOT) &&
           furnace->getItem(2).count == 2);
  }

  // 8. N-P1-8: VehicleEntity::ignoreExplosion guards both Minecart & Boat when
  //    indirectSource is a Mob and mobGriefing == false.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto creeper = createMob(world, "minecraft:creeper");
    assert(creeper != nullptr);
    creeper->setPos(4.5, 64.0, 4.5);
    creeper->setNoAi(true);
    world.addEntity(creeper);

    auto player = std::make_shared<ServerPlayer>(world, Vec3{10.5, 64.0, 4.5},
                                                 "Blaster");
    world.addEntity(player);

    auto cart = std::make_shared<Minecart>(world, Vec3{5.0, 64.0, 4.5});
    auto boat = std::make_shared<Boat>(world, Vec3{4.0, 64.0, 4.5});
    world.addEntity(cart);
    world.addEntity(boat);

    world.rules.mobGriefing = false;
    assert(cart->ignoreExplosion(world, ExplosionInteraction::Mob,
                                 creeper.get()));
    assert(boat->ignoreExplosion(world, ExplosionInteraction::Mob,
                                 creeper.get()));
    assert(!cart->ignoreExplosion(world, ExplosionInteraction::Tnt,
                                  player.get()));
    assert(!boat->ignoreExplosion(world, ExplosionInteraction::Tnt, nullptr));

    world.explode(creeper.get(), {4.5, 64.0, 4.5}, 3.0f, false, nullptr,
                  ExplosionInteraction::Mob);
    assert(!cart->isRemoved() && cart->damage == 0.0f);
    assert(!boat->isRemoved() && boat->damage == 0.0f);

    world.rules.mobGriefing = true;
    assert(!cart->ignoreExplosion(world, ExplosionInteraction::Mob,
                                  creeper.get()));
    assert(!boat->ignoreExplosion(world, ExplosionInteraction::Mob,
                                  creeper.get()));
  }

  // 9. N-P2-3: AbstractBoat rider positioning & +-105 deg yaw clamping +
  //    2-passenger animal orientation + CAN_TURN_IN_BOATS exemption.
  {
    World world;
    buildStoneFloor(world, 0, 0);
    auto boat = std::make_shared<Boat>(world, Vec3{4.5, 64.0, 4.5});
    boat->yaw = 0.0f;
    world.addEntity(boat);

    auto rider = std::make_shared<ServerPlayer>(world, Vec3{4.5, 64.0, 4.5},
                                                "ClampedRider");
    world.addEntity(rider);
    assert(rider->startRiding(*boat, true));
    rider->yaw = 160.0f;
    rider->oldYaw = 160.0f;
    boat->onPassengerTurned(*rider);
    assert(std::abs(rider->yaw - 105.0f) < 1e-4f);
    assert(std::abs(rider->oldYaw - 105.0f) < 1e-4f);
    assert(std::abs(rider->yBodyRot - 0.0f) < 1e-4f);
    assert(std::abs(rider->getYHeadRot() - 105.0f) < 1e-4f);

    rider->yaw = -150.0f;
    rider->oldYaw = -150.0f;
    boat->positionRider(*rider);
    assert(std::abs(rider->yaw - (-105.0f)) < 1e-4f);
    assert(std::abs(rider->getYHeadRot() - (-105.0f)) < 1e-4f);
    rider->stopRiding();

    // Two Animals in Boat get +90 (even id) or +270 (odd id) body/head offset.
    auto pig = createMob(world, "minecraft:pig");
    auto cow = createMob(world, "minecraft:cow");
    assert(pig != nullptr && cow != nullptr);
    pig->setNoAi(true);
    cow->setNoAi(true);
    world.addEntity(pig);
    world.addEntity(cow);
    assert(pig->startRiding(*boat, true));
    assert(cow->startRiding(*boat, true));
    pig->yaw = 0.0f;
    cow->yaw = 0.0f;
    boat->positionRider(*pig);
    boat->positionRider(*cow);
    const float expectedPigOffset = (pig->id % 2 == 0) ? 90.0f : 270.0f;
    const float expectedCowOffset = (cow->id % 2 == 0) ? 90.0f : 270.0f;
    assert(std::abs(pig->yBodyRot - expectedPigOffset) < 1e-4f);
    assert(std::abs(pig->getYHeadRot() - expectedPigOffset) < 1e-4f);
    assert(std::abs(cow->yBodyRot - expectedCowOffset) < 1e-4f);
    assert(std::abs(cow->getYHeadRot() - expectedCowOffset) < 1e-4f);
    boat->ejectPassengers();

    // Entity in EntityTypeTag::CanTurnInBoats (breeze) is NOT clamped.
    auto breeze = createMob(world, "minecraft:breeze");
    assert(breeze != nullptr);
    breeze->setNoAi(true);
    world.addEntity(breeze);
    assert(breeze->startRiding(*boat, true));
    breeze->yaw = 170.0f;
    boat->positionRider(*breeze);
    assert(std::abs(breeze->yaw - 170.0f) < 1e-4f);
  }
}

void testArmorStandDecorativeDamageAndPose() {
  World world;
  world.loadChunk(0, 0);
  ServerPlayer player(world, {4.5, 64, 4.5}, "StandTester");
  player.creative = false;
  auto mob = createMob(world, "minecraft:pig");
  assert(mob);
  ArmorStand stand(world, {4.5, 64, 4.5});
  auto hit = DamageSource::fromKind(DamageKind::PlayerAttack, &player, &player);
  hit.alwaysKillsArmorStands = true;
  stand.setInvulnerable(true);
  assert(!stand.hurtServer(world, hit, 1.0f) && !stand.isRemoved());
  stand.setInvulnerable(false);
  player.mayBuild = false;
  assert(!stand.hurtServer(world, hit, 1.0f) && !stand.isRemoved());
  world.rules.mobGriefing = false;
  auto blast = DamageSource::fromKind(DamageKind::Explosion, mob.get(), mob.get());
  blast.bypassesInvulnerability = true;
  assert(!stand.hurtServer(world, blast, 1.0f) && !stand.isRemoved());

  auto components = std::make_shared<ItemComponentData>();
  auto equippable = nbt::Tag::makeCompound();
  equippable.put("slot", nbt::Tag::makeString("head"));
  components->setExtra("minecraft:equippable", equippable);
  components->getOrEmplace<ComponentId::Enchantments>()["minecraft:vanishing_curse"] = 1;
  player.setItemSlot(EquipmentSlot::MainHand, ItemStack(Items::STICK, 1, components));
  assert(stand.interactAt(world, player, {}));
  assert(stand.getItemBySlot(EquipmentSlot::Head).is(Items::STICK));

  auto data = nbt::Tag::makeCompound();
  auto pose = nbt::Tag::makeCompound();
  pose.put("Head", nbt::Tag::makeList(5, {nbt::Tag::makeFloat(450),
                                          nbt::Tag::makeFloat(-725),
                                          nbt::Tag::makeFloat(0)}));
  data.put("Pose", std::move(pose));
  stand.setLeftArmPose({23, 45, 67});
  stand.readAdditionalSaveData(data);
  assert((stand.headPose() == Rotations3f{90, -5, 0}));
  assert((stand.bodyPose() == Rotations3f{}));
  assert((stand.leftArmPose() == Rotations3f{-10, 0, -10}));

  stand.setItemSlot(EquipmentSlot::Head, ItemStack(Items::STICK, 1, components));
  stand.setCustomName(std::string("Named Stand"));
  player.mayBuild = true;
  world.rules.entityDrops = false;
  assert(stand.hurtServer(world, hit, 1.0f) && stand.isRemoved());
  assert(world.entities.size() == 1);
  const auto *drop = dynamic_cast<const ItemEntity *>(world.entities.front().get());
  assert(drop && drop->item.is("minecraft:armor_stand"));
  assert(drop->item.components && drop->item.components->customNamePlain() == "Named Stand");

  ArmorStand noDrops(world, {5.5, 64, 4.5});
  noDrops.setItemSlot(EquipmentSlot::Head, itemStack("stone"));
  world.rules.blockDrops = false;
  assert(noDrops.hurtServer(world, hit, 1.0f));
  assert(world.entities.size() == 1);
}

void testHangingDecorationsAndLeashes() {
  World world;
  world.loadChunk(0, 0);
  const Pos anchor{4, 64, 4};
  auto frame = std::make_shared<GlowItemFrame>(anchor, Direction::South);
  frame->fixed = true;
  assert(frame->survives(world));
  frame->fixed = false;
  assert(!frame->survives(world));
  world.setBlock({4, 64, 3}, defaultState("stone"), 0);
  world.setBlock(anchor, defaultState("stone"), 0);
  assert(!frame->survives(world));
  world.setBlock(anchor, airState(), 0);
  world.setBlock({4, 62, 4}, defaultState("stone"), 0);
  world.setBlock({4, 63, 3}, defaultState("stone"), 0);
  world.setBlock({4, 63, 4}, defaultState("repeater"), 0);
  assert(!ItemFrame(anchor, Direction::Up).survives(world));
  world.setBlock({4, 64, 3}, defaultState("repeater"), 0);
  assert(frame->survives(world));
  world.setBlock({4, 64, 3}, defaultState("stone"), 0);
  world.addEntity(frame);
  assert(frame->survives(world));
  assert(!ItemFrame(anchor, Direction::South).survives(world));

  auto map = std::make_shared<ItemComponentData>();
  map->set<ComponentId::MapId>(3);
  const Aabb edge{4.94, 64.4, 4.01, 4.98, 64.6, 4.05};
  assert(world.entitiesIn(edge).empty());
  frame->setFramedItem(world, ItemStack(Items::FILLED_MAP, 1, map));
  assert(frame->boundingBox().maxX == 5.0);
  assert(frame->boundingBox().maxZ == 4.0625);
  assert(world.entitiesIn(edge) == std::vector<Entity *>{frame.get()});
  frame->setRotation(world, 5);
  frame->dropChance = 0;
  frame->setInvulnerable(true);
  assert(!frame->hurt(world, DamageKind::Generic, 1.0f));
  frame->setInvulnerable(false);
  assert(frame->hurt(world, DamageKind::Generic, 1.0f));
  assert(!frame->isRemoved() && frame->framedItem().empty());
  assert(world.entitiesIn(edge).empty() && world.entities.size() == 1);
  frame->setFramedItem(world, itemStack("stick"));
  assert(frame->getAnalogOutput() == 6);
  frame->fixed = true;
  frame->setInvisible(true);
  frame->readAdditionalSaveData(nbt::Tag::makeCompound());
  assert(!frame->fixed && !frame->isInvisible() && frame->framedItem().empty());
  assert(frame->rotation() == 0 && frame->dropChance == 1.0f);
  assert(frame->attachDirection() == Direction::Down);
  frame->fixed = true;
  assert(!frame->hurt(world, DamageKind::Generic, 1.0f));
  assert(frame->hurt(world, DamageKind::GenericKill, 1.0f));
  assert(frame->isRemoved() && world.entities.size() == 1);

  ServerPlayer creative(world, {4.5, 64, 5.5}, "FrameTester");
  creative.creative = true;
  ItemFrame creativeFrame(anchor, Direction::South);
  creativeFrame.setFramedItem(world, itemStack("stick"));
  const auto creativeHit =
      DamageSource::fromKind(DamageKind::PlayerAttack, &creative, &creative);
  assert(creativeFrame.hurtServer(world, creativeHit, 1.0f));
  assert(creativeFrame.framedItem().empty() && !creativeFrame.isRemoved());
  assert(world.entities.size() == 1);
  creativeFrame.setFramedItem(world, itemStack("stick"));
  assert(creativeFrame.hurt(world, DamageKind::Explosion, 1.0f));
  assert(creativeFrame.framedItem().empty() && creativeFrame.isRemoved());
  assert(world.entities.size() == 3);

  PaintingEntity painting(anchor, Direction::East, "minecraft:pointer");
  const Aabb large = painting.boundingBox();
  assert(large.maxY - large.minY == 4.0);
  assert(large.maxZ - large.minZ == 4.0);
  assert(large.maxX - large.minX == 0.0625);
  painting.setVariant("test:custom");
  auto paintingData = nbt::Tag::makeCompound();
  painting.addAdditionalSaveData(paintingData);
  painting.setVariant("minecraft:kebab");
  painting.readAdditionalSaveData(paintingData);
  assert(painting.variant() == "test:custom");
  assert(painting.paintingWidth() == 1 && painting.paintingHeight() == 1);

  auto player = std::make_shared<ServerPlayer>(world, Vec3{2.5, 64, 2.5}, "KnotTester");
  player->creative = false;
  world.addEntity(player);
  auto knot = LeashFenceKnotEntity::createKnot(world, {2, 64, 2});
  auto nearPig = createMob(world, "minecraft:pig");
  auto farPig = createMob(world, "minecraft:pig");
  nearPig->setPos(3.5, 64, 2.5);
  farPig->setPos(13.5, 64, 2.5);
  world.addEntity(nearPig);
  world.addEntity(farPig);
  nearPig->setLeashedTo(*player);
  farPig->setLeashedTo(*player);
  assert(knot->interact(world, *player));
  assert(nearPig->getLeashHolder() == knot);
  assert(farPig->getLeashHolder() == player);
  player->setItemSlot(EquipmentSlot::OffHand, itemStack(Items::SHEARS));
  assert(knot->interact(world, *player, true));
  assert(player->getItemBySlot(EquipmentSlot::OffHand).damageValue() == 1);
  assert(!nearPig->getLeashHolder() && knot->isRemoved());
}

void testEndCrystalDecorativeDamageAndReload() {
  class DamageProbe final : public Entity {
  public:
    DamageProbe() : Entity("minecraft:pig") {}
    void tick(World &) override {}
    bool hurtServer(World &, const DamageSource &source, float) override {
      causing = source.causingEntity;
      direct = source.directEntity;
      return true;
    }
    const Entity *causing = nullptr;
    const Entity *direct = nullptr;
  };

  World world;
  world.loadChunk(0, 0);
  world.setDragonFight(std::make_unique<EndDragonFight>());
  world.setBlock({8, 63, 8}, defaultState("soul_soil"), 0);
  EndCrystal crystal(world, {8.5, 64, 8.5});
  crystal.tick(world);
  assert(world.getBlock({8, 64, 8}).is(Blocks::SOUL_FIRE));
  crystal.setShowBottom(false);
  crystal.setBeamTarget(Pos{3, 65, 3});
  crystal.readAdditionalSaveData(nbt::Tag::makeCompound());
  assert(crystal.showsBottom() && !crystal.getBeamTarget());
  assert(crystal.entityData().get<bool>(EndCrystal::kDataShowBottomId));
  assert(!crystal.entityData().get<std::optional<Pos>>(EndCrystal::kDataBeamTargetId));

  auto probe = std::make_shared<DamageProbe>();
  probe->setPos(10.5, 64, 8.5);
  world.addEntity(probe);
  ServerPlayer player(world, {8.5, 64, 7.5}, "CrystalTester");
  player.creative = false;
  crystal.setInvulnerable(true);
  assert(!crystal.hurtServer(world, DamageSource::fromKind(DamageKind::PlayerAttack,
                                                       &player, &player), 1.0f));
  player.creative = true;
  assert(crystal.hurtServer(world, DamageSource::fromKind(DamageKind::PlayerAttack,
                                                        &player, &player), 1.0f));
  assert(crystal.isRemoved() && probe->causing == &player && probe->direct == &crystal);

  auto *fight = world.dragonFight();
  fight->setDragonKilledFlag(true);
  fight->setExitPortalLocation(Pos{8, 64, 8});
  std::vector<std::shared_ptr<EndCrystal>> respawnCrystals;
  for (const Vec3 pos : {Vec3{5.5, 65, 8.5}, Vec3{11.5, 65, 8.5},
                         Vec3{8.5, 65, 5.5}, Vec3{8.5, 65, 11.5}}) {
    auto next = std::make_shared<EndCrystal>(world, pos);
    world.addEntity(next);
    respawnCrystals.push_back(std::move(next));
  }
  fight->tryRespawn(world);
  assert(fight->isRespawning());
  Entity &respawnCrystal = *respawnCrystals.front();
  respawnCrystal.kill(world);
  assert(respawnCrystal.isRemoved() && !fight->isRespawning());
}

void testDisplayMatrixTextAndAttackInteraction() {
  BlockDisplayEntity display;
  auto data = nbt::Tag::makeCompound();
  std::vector<nbt::Tag> matrix;
  for (float value : {2.f, 1.f, 0.f, 3.f, 1.f, 2.f, 0.f, 4.f,
                      0.f, 0.f, -1.f, 5.f, 0.f, 0.f, 0.f, 1.f})
    matrix.push_back(nbt::Tag::makeFloat(value));
  data.put("transformation", nbt::Tag::makeList(5, std::move(matrix)));
  auto brightness = nbt::Tag::makeCompound();
  brightness.put("block", nbt::Tag::makeInt(16));
  brightness.put("sky", nbt::Tag::makeInt(7));
  data.put("brightness", std::move(brightness));
  data.put("start_interpolation", nbt::Tag::makeInt(3));
  display.setBrightness(DisplayBrightness{6, 7});
  display.readAdditionalSaveData(data);
  const auto transform = display.transformation();
  assert((transform.translation == Vector3f{3, 4, 5}));
  assert(transform.scale.x * transform.scale.y * transform.scale.z < 0);
  const auto rotate = [](Quaternionf q, Vec3 v) {
    const Vec3 u{q.x, q.y, q.z};
    const double dot = u.x * v.x + u.y * v.y + u.z * v.z;
    const Vec3 cross{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z,
                     u.x * v.y - u.y * v.x};
    return v * (q.w * q.w - u.lengthSqr()) + u * (2 * dot) + cross * (2 * q.w);
  };
  const auto reconstruct = [&](Vec3 v) {
    const Vec3 right = rotate(transform.rightRotation, v);
    return rotate(transform.leftRotation, right.multiply(
        transform.scale.x, transform.scale.y, transform.scale.z));
  };
  assert((reconstruct({1, 0, 0}) - Vec3{2, 1, 0}).length() < 1e-5);
  assert((reconstruct({0, 1, 0}) - Vec3{1, 2, 0}).length() < 1e-5);
  assert((reconstruct({0, 0, 1}) - Vec3{0, 0, -1}).length() < 1e-5);
  assert(!display.brightness() && display.startInterpolation() == 3);
  auto saved = nbt::Tag::makeCompound();
  display.addAdditionalSaveData(saved);
  assert(!saved.get("start_interpolation"));

  TextDisplayEntity text;
  auto component = nbt::Tag::makeCompound();
  component.put("selector", nbt::Tag::makeString("@p"));
  component.put("color", nbt::Tag::makeString("gold"));
  data.put("text", component);
  text.readAdditionalSaveData(data);
  saved = nbt::Tag::makeCompound();
  text.addAdditionalSaveData(saved);
  assert(text.needsTextResolution() && saved.get("text") &&
         *saved.get("text") == component);
  text.setText("plain");
  text.addAdditionalSaveData(saved);
  assert(!text.needsTextResolution() && saved.get("text")->asStringView() == "plain");

  World world;
  world.setGameTime(80);
  ServerPlayer player(world, {}, "InteractionTester");
  StepProbeEntity projectile;
  InteractionEntity interaction;
  const auto source = DamageSource::fromKind(DamageKind::Projectile, &player, &projectile);
  assert(!interaction.hurtServer(world, source, 1.0f));
  assert(!interaction.attackRecord() && !interaction.canBeHitByProjectile());
  assert(!interaction.attackByPlayer(world, player));
  assert(interaction.attackRecord()->player == player.uuid);
  assert(interaction.attackRecord()->timestamp == 80);
  interaction.setResponse(true);
  assert(interaction.attackByPlayer(world, player));
}

} // namespace

int main() {
  testOrbFireDamageAndSpawn();
  testEntityTypeRegistry();
  testSynchedEntityDataAndPose();
  testStepUpSupportAndEntityCollisions();
  testFluidInteraction();
  testSweptInsideBlockEffects();
  testRidingAndVehicleTree();
  testPassengerVehicleAttachments();
  testEntitiesInPreservesSectionInsertionOrder();
  testEntitySectionBucketBoxOrderAndBitmaps();
  testNonPushableFilteringAndSameTickDiscard();
  testIndexedEntityLookups();
  testImmediateOnMoveAndOnRemoveLifecycle();
  testEntityTickListCopyOnWriteAndOrder();
  testWorldMovePreservesEntityLifecycleCallbacks();
  testSectionStorageFastPathMatchesFallbackOrder();
  testTombstoneAndCompactionPreservesInsertionOrder();
  testSoaPushIntraTickOrderAndDirectCall();
  testSoaPushSurvivesCompaction();
  testSoaPushFlushesOnMoveDiscardAndExplode();
  testRidingTogglesSimplePushTargetAndSlowPath();
  testHasBlockCollisionParity();
  testStationaryInsideBlockEffectsAndGetOnPosParity();
  testFluidFastPathsAndWaterloggedParity();
  testSynchedEntityDataCachedMirrors();
  testNoCollisionSingleCellFastPathParity();
  testItemEntityVanilla261Parity();
  testItemOverlapAndWaterFireOrder();
  testPerTypeSectionIndexAndAvoidEntityGoal();
  testVehicleNoGravityParity();
  testMinecartOccupiedAndContainerSlowdownParity();
  testMinecartExperimentalMovementParity();
  testMinecartActivatorEjectionAutoBoardingFurnaceAndTnt();
  testBoatBuoyancyFrictionBubbleColumnPaddlesAndBoarding();
  testTrackAStepUpWorldBorderAndFallResetClip();
  testTrackACrammingTeamRulesAndSectionVisibility();
  testTrackAWindBurstExplosionExposureAndCodecPassengerSkip();
  testBatch1Worker3TrackABAuditFixes();
  testBatch2Worker2VehicleAuditFixes();
  testArmorStandDecorativeDamageAndPose();
  testHangingDecorationsAndLeashes();
  testEndCrystalDecorativeDamageAndReload();
  testDisplayMatrixTextAndAttackInteraction();
  return 0;
}
