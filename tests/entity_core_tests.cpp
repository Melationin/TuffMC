#include "redstone/world/level/engine.hpp"
#include "redstone/world/entity/entity.hpp"
#include "redstone/world/entity/living_entity.hpp"
#include "redstone/world/entity/player.hpp"
#include "redstone/world/entity/vehicles.hpp"

#include <cassert>
#include <cmath>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {
using namespace redstone;

class StepProbeEntity final : public Entity {
public:
  StepProbeEntity() : Entity("minecraft:player") {}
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
  assert(bucket.entities.size() == bucket.pendingPushDelta.size());
  std::size_t live = 0;
  std::size_t pushables = 0;
  std::size_t hardColliders = 0;
  std::size_t minecarts = 0;
  std::size_t items = 0;
  std::size_t simplePushTargets = 0;
  std::size_t pendingPushes = 0;
  for (std::size_t i = 0; i < bucket.entities.size(); ++i) {
    const Entity *e = bucket.entities[i];
    if (e == nullptr) {
      assert(!bucket.active.test(i));
      assert(!bucket.pushable.test(i));
      assert(!bucket.hardCollider.test(i));
      assert(!bucket.minecart.test(i));
      assert(!bucket.item.test(i));
      assert(!bucket.simplePushTarget.test(i));
      assert(!bucket.pendingPush.test(i));
      assert(bucket.pendingPushDelta[i].x == 0.0 &&
             bucket.pendingPushDelta[i].z == 0.0);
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
    const bool expectedSimple = !e->isRemoved() && e->isPushable() &&
                                !e->isPlayer() && !e->noPhysics &&
                                !e->isPassenger() && !e->isVehicle();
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
    pendingPushes += bucket.pendingPush.test(i) ? 1u : 0u;
  }
  assert(bucket.liveCount() == live);
  assert(bucket.pushable.count == pushables);
  assert(bucket.hardCollider.count == hardColliders);
  assert(bucket.minecart.count == minecarts);
  assert(bucket.item.count == items);
  assert(bucket.simplePushTarget.count == simplePushTargets);
  assert(bucket.pendingPush.count == pendingPushes);
  if (bucket.size() <= 64u) {
    assert(bucket.active.overflowWords.empty());
    assert(bucket.pushable.overflowWords.empty());
    assert(bucket.hardCollider.overflowWords.empty());
    assert(bucket.minecart.overflowWords.empty());
    assert(bucket.item.overflowWords.empty());
    assert(bucket.simplePushTarget.overflowWords.empty());
    assert(bucket.pendingPush.overflowWords.empty());
  } else {
    const std::size_t words = bucket.wordCount();
    assert(bucket.active.overflowWords.size() == words);
    assert(bucket.pushable.overflowWords.size() == words);
    assert(bucket.hardCollider.overflowWords.size() == words);
    assert(bucket.minecart.overflowWords.size() == words);
    assert(bucket.item.overflowWords.size() == words);
    assert(bucket.simplePushTarget.overflowWords.size() == words);
    assert(bucket.pendingPush.overflowWords.size() == words);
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
        ItemStack{"minecraft:stone", 1});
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
                                           ItemStack{"minecraft:iron_ingot", 1});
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

void testImmediateOnMoveAndOnRemoveLifecycle() {
  World world;
  world.loadChunk(0, 0);
  world.loadChunk(1, 0);

  std::vector<int> removedIds;
  world.entityRemovedObserver = [&](int id) { removedIds.push_back(id); };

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
  w2.entityRemovedObserver = [&](int id) { removedIds.push_back(id); };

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
            ItemStack{"minecraft:stone", 1});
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
      ItemStack{"minecraft:stone", 1});
  auto highEntity = std::make_shared<ItemEntity>(
      world, Vec3{8.0, 40.0 * 16.0 + 8.0, 8.0},
      ItemStack{"minecraft:stone", 1});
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
                                         ItemStack{"minecraft:stone", 1});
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
  assert(bucket->pendingPush.empty());
  assert(world.entitySectionStorage().dirtyPushBucketCountForTest() == 0u);

  // Reset velocities and test intra-tick push order parity during tickEntities().
  mobA->setPos(4.5, 64.0, 4.5);
  mobB->setPos(4.7, 64.0, 4.5);
  mobA->deltaMovement = {};
  mobB->deltaMovement = {};
  mobA->motionRevision = 0;
  mobB->motionRevision = 0;

  // Hook mobA post-tick to assert mobB still has deferred pendingPush until mobB ticks.
  bool sawPendingBeforeMobBTick = false;
  auto mobA2 = std::make_shared<PushObserverLiving>(
      std::function<void(World &, PushObserverLiving &)>{},
      [&](World &w, PushObserverLiving &) {
        const EntitySectionBucket *b =
            w.findEntitySectionBucket(mobB->entitySection);
        assert(b != nullptr);
        sawPendingBeforeMobBTick =
            b->pendingPush.test(mobB->entitySectionIndex);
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
  assert(sawPendingBeforeMobBTick);
  // mobB2 must have received mobA2's push BEFORE mobB2.tick() started.
  assert(mobB2->entryMotionRevision >= 1u);
  assert(mobB2->entryDelta.x > 0.01);
  // mobA2 must have received mobB2's push flushed by end of tickEntities().
  assert(mobA2->motionRevision >= 2u);
  assert(mobA2->deltaMovement.x < 0.0);
  const EntitySectionBucket *b2 =
      world2.findEntitySectionBucket(mobA2->entitySection);
  assert(b2 != nullptr);
  assert(b2->pendingPush.empty());
  assert(world2.entitySectionStorage().dirtyPushBucketCountForTest() == 0u);
  assertBucketInvariants(*b2);
}

void testSoaPushSurvivesCompaction() {
  World world;
  buildStoneFloor(world, 0, 0);

  std::vector<std::shared_ptr<PushObserverLiving>> mobs;
  // First mob triggers pushes onto > 64 mobs, then discards indices 1..40 in postTick
  // to force EntitySectionBucket::compact() while pendingPush bits are live!
  auto pusher = std::make_shared<PushObserverLiving>(
      std::function<void(World &, PushObserverLiving &)>{},
      [&](World &w, PushObserverLiving &) {
        const EntitySectionBucket *bucket =
            w.findEntitySectionBucket(mobs.front()->entitySection);
        assert(bucket != nullptr);
        assert(bucket->size() == 80u);
        assert(!bucket->pendingPush.empty());
        assert(!bucket->simplePushTarget.overflowWords.empty());
        assertBucketInvariants(*bucket);

        for (std::size_t i = 1; i <= 40; ++i) {
          const std::uint64_t revBefore = mobs[i]->motionRevision;
          const Vec3 velBefore = mobs[i]->deltaMovement;
          mobs[i]->discard();
          // Pending push on discarded slot must flush before removal!
          assert(mobs[i]->motionRevision > revBefore);
          assert(mobs[i]->deltaMovement.x != velBefore.x ||
                 mobs[i]->deltaMovement.z != velBefore.z);
        }
        // 40 live out of 80 -> compacted below 64 (overflow -> inline) with pendingPush preserved!
        bucket = w.findEntitySectionBucket(mobs.front()->entitySection);
        assert(bucket != nullptr);
        assert(bucket->size() == 40u);
        assert(bucket->liveCount() == 40u);
        assert(bucket->pendingPush.overflowWords.empty());
        assert(!bucket->pendingPush.empty());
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
  assert(world.entitySectionStorage().dirtyPushBucketCountForTest() == 0u);
  const EntitySectionBucket *bucket =
      world.findEntitySectionBucket(pusher->entitySection);
  assert(bucket != nullptr);
  assert(bucket->pendingPush.empty());
  assertBucketInvariants(*bucket);

  // Every surviving mob (indices 41..79) must have received its exact pending push before its tick!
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
        assert(bucket->pendingPush.test(mobMove->entitySectionIndex));
        assert(bucket->pendingPush.test(mobDiscard->entitySectionIndex));
        assert(bucket->pendingPush.test(mobExplode->entitySectionIndex));

        // 1. Cross-section setPos (onEntityMove) must flush pendingPush first.
        const std::uint64_t oldSec = mobMove->entitySection;
        mobMove->setPos(20.5, 64.0, 5.0);
        assert(mobMove->entitySection != oldSec);
        assert(mobMove->motionRevision == 1u);
        assert(mobMove->deltaMovement.x > 0.0);

        // 2. discard() (eraseAt) must flush pendingPush first.
        mobDiscard->discard();
        assert(mobDiscard->motionRevision == 1u);
        assert(mobDiscard->deltaMovement.x > 0.0);

        // 3. World::explode() far from mobExplode must flush all pending pushes first.
        assert(bucket->pendingPush.test(mobExplode->entitySectionIndex));
        w.explode(nullptr, {12.5, 65.0, 12.5}, 1.0f, false);
        assert(mobExplode->motionRevision == 1u);
        assert(mobExplode->deltaMovement.x > 0.0);
        assert(w.entitySectionStorage().dirtyPushBucketCountForTest() == 0u);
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
  assert(world.entitySectionStorage().dirtyPushBucketCountForTest() == 0u);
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

} // namespace

int main() {
  testEntityTypeRegistry();
  testSynchedEntityDataAndPose();
  testStepUpSupportAndEntityCollisions();
  testFluidInteraction();
  testSweptInsideBlockEffects();
  testRidingAndVehicleTree();
  testEntitiesInPreservesSectionInsertionOrder();
  testEntitySectionBucketBoxOrderAndBitmaps();
  testNonPushableFilteringAndSameTickDiscard();
  testImmediateOnMoveAndOnRemoveLifecycle();
  testEntityTickListCopyOnWriteAndOrder();
  testWorldMovePreservesEntityLifecycleCallbacks();
  testSectionStorageFastPathMatchesFallbackOrder();
  testTombstoneAndCompactionPreservesInsertionOrder();
  testSoaPushIntraTickOrderAndDirectCall();
  testSoaPushSurvivesCompaction();
  testSoaPushFlushesOnMoveDiscardAndExplode();
  testRidingTogglesSimplePushTargetAndSlowPath();
  return 0;
}
