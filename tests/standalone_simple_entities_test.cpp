#include "tuff/core/allocator.hpp"
#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/simulation/entity_damage.hpp"
#include "tuff/simulation/entity_motion.hpp"
#include "tuff/simulation/entity_queries.hpp"
#include "tuff/simulation/explosion_exposure.hpp"
#include "tuff/simulation/explosion_kernel.hpp"
#include "tuff/simulation/entity_spatial_index.hpp"
#include "tuff/simulation/entity_tick_list.hpp"
#include "tuff/simulation/entity_tracking.hpp"
#include "tuff/simulation/entity_tick_pass.hpp"
#include "tuff/simulation/simple_entity_kernels.hpp"
#include "tuff/simulation/falling_block_core.hpp"
#include "tuff/simulation/fluid/entity_fluid.hpp"
#include "tuff/simulation/minecart_motion.hpp"
#include "tuff/world/item/item.hpp"
#include "tuff/world/block/block.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace tuff;

namespace {

bool approx(double a, double b, double tol = 1.0e-9) {
  return std::abs(a - b) <= tol;
}

// ---------------------------------------------------------------------------
// 1. Concept positive & negative static_assert checks.
// ---------------------------------------------------------------------------

struct StrictPrimedTntHooks {
  Vec3 dm{};
  void handlePortal() {}
  bool isNoGravity() const { return false; }
  Vec3 &deltaMovement() { return dm; }
  void move(const Vec3 &) {}
  void move(Vec3 &) = delete;
  void applyEffectsFromBlocks() {}
  bool isOnGround() const { return false; }
  int decrementFuse() { return 1; }
  void discard() {}
  void explode() {}
  void updateFluidInteraction() {}
};
static_assert(PrimedTntStepHooks<StrictPrimedTntHooks>);

struct BadTntMutableMoveHooks : StrictPrimedTntHooks {
  void move(Vec3 &) {}
  void move(const Vec3 &) = delete;
};
static_assert(!PrimedTntStepHooks<BadTntMutableMoveHooks>);

struct BadTntValueDeltaHooks : StrictPrimedTntHooks {
  Vec3 deltaMovement() { return dm; }
};
static_assert(!PrimedTntStepHooks<BadTntValueDeltaHooks>);

struct BadTntMissingExplodeHooks {
  Vec3 dm{};
  void handlePortal() {}
  bool isNoGravity() const { return false; }
  Vec3 &deltaMovement() { return dm; }
  void move(const Vec3 &) {}
  void applyEffectsFromBlocks() {}
  bool isOnGround() const { return false; }
  int decrementFuse() { return 1; }
  void discard() {}
  void updateFluidInteraction() {}
};
static_assert(!PrimedTntStepHooks<BadTntMissingExplodeHooks>);

struct StrictItemEntityHooks {
  int delay = 0;
  int ageVal = 0;
  Vec3 dm{};
  bool isItemEmpty() const { return false; }
  void discard() {}
  void baseTick() {}
  bool isRemoved() const { return false; }
  int &pickupDelay() { return delay; }
  Vec3 captureOldPosition() { return {}; }
  FluidDepths depths{};
  bool disabled = false;
  FluidDepths fluidDepths() const { return depths; }
  bool isNoGravity() const { return disabled; }
  Vec3 &deltaMovement() { return dm; }
  bool refreshNoPhysics() { return false; }
  void pushOutOfBlocks() {}
  bool isOnGround() const { return false; }
  int tickCount() const { return 0; }
  int entityId() const { return 1; }
  void applyEffectsFromBlocksForLastMovements() {}
  void move(const Vec3 &) {}
  void move(Vec3 &) = delete;
  Vec3 position() const { return {}; }
  void onPositionMoved(const Vec3 &) {}
  void onPositionMoved(Vec3 &) = delete;
  void applyEffectsFromBlocks() {}
  double groundFriction() const { return 0.6; }
  bool isMergable() const { return false; }
  void mergeWithNeighbours() {}
  int &age() { return ageVal; }
  void updateFluidInteraction() {}
};
static_assert(ItemEntityStepHooks<StrictItemEntityHooks>);

struct BadItemValueDelayHooks : StrictItemEntityHooks {
  int pickupDelay() { return delay; }
};
static_assert(!ItemEntityStepHooks<BadItemValueDelayHooks>);

struct BadItemValueAgeHooks : StrictItemEntityHooks {
  int age() { return ageVal; }
};
static_assert(!ItemEntityStepHooks<BadItemValueAgeHooks>);

struct BadItemMutableOnMovedHooks : StrictItemEntityHooks {
  void onPositionMoved(Vec3 &) {}
  void onPositionMoved(const Vec3 &) = delete;
};
static_assert(!ItemEntityStepHooks<BadItemMutableOnMovedHooks>);

struct BadItemValueDeltaHooks : StrictItemEntityHooks {
  Vec3 deltaMovement() { return dm; }
};
static_assert(!ItemEntityStepHooks<BadItemValueDeltaHooks>);

struct StrictFallingBlockHooks {
  Vec3 dm{};
  bool isBlockStateAir() const { return false; }
  void discard() {}
  void handlePortal() {}
  int incrementTime() { return 1; }
  bool isNoGravity() const { return false; }
  Vec3 &deltaMovement() { return dm; }
  void move(const Vec3 &) {}
  void move(Vec3 &) = delete;
  void applyEffectsFromBlocks() {}
  bool skipLanding() const { return false; }
  Vec3 position() const { return {}; }
  bool checkConcreteWaterContact(Pos &) { return false; }
  bool checkConcreteWaterContact(Pos &&) = delete;
  bool isOnGround() const { return false; }
  int minY() const { return -64; }
  int maxY() const { return 320; }
  void dropIfAllowed() {}
  BlockState getBlock(const Pos &) const { return {}; }
  BlockState getBlock(Pos &) const = delete;
  bool isCancelDrop() const { return false; }
  bool canPlaceAt(const Pos &, const BlockState &, bool) const { return true; }
  bool canPlaceAt(Pos &, const BlockState &, bool) const = delete;
  bool canPlaceAt(const Pos &, BlockState &, bool) const = delete;
  bool placeLandedBlock(const Pos &, const BlockState &) { return true; }
  bool placeLandedBlock(Pos &, const BlockState &) = delete;
  bool placeLandedBlock(const Pos &, BlockState &) = delete;
  void onLanded(const Pos &, const BlockState &) {}
  void onLanded(Pos &, const BlockState &) = delete;
  void onLanded(const Pos &, BlockState &) = delete;
  bool shouldDropItem() const { return true; }
  void onBrokenAfterFall(const Pos &) {}
  void onBrokenAfterFall(Pos &) = delete;
  void dropItemNow() {}
  void onCancelDropBeforeDiscard(const Pos &) {}
  void onCancelDropBeforeDiscard(Pos &) = delete;
};
static_assert(FallingBlockStepHooks<StrictFallingBlockHooks>);

struct BadFallingMutableGetBlockHooks : StrictFallingBlockHooks {
  BlockState getBlock(Pos &) const { return {}; }
  BlockState getBlock(const Pos &) const = delete;
};
static_assert(!FallingBlockStepHooks<BadFallingMutableGetBlockHooks>);

struct BadFallingRvalueWaterCheckHooks : StrictFallingBlockHooks {
  bool checkConcreteWaterContact(Pos &&) { return false; }
  bool checkConcreteWaterContact(Pos &) = delete;
};
static_assert(!FallingBlockStepHooks<BadFallingRvalueWaterCheckHooks>);

struct BadFallingMutableCanPlaceHooks : StrictFallingBlockHooks {
  bool canPlaceAt(const Pos &, BlockState &, bool) const { return true; }
  bool canPlaceAt(const Pos &, const BlockState &, bool) const = delete;
};
static_assert(!FallingBlockStepHooks<BadFallingMutableCanPlaceHooks>);

struct BadFallingMutableOnLandedHooks : StrictFallingBlockHooks {
  void onLanded(const Pos &, BlockState &) {}
  void onLanded(const Pos &, const BlockState &) = delete;
};
static_assert(!FallingBlockStepHooks<BadFallingMutableOnLandedHooks>);

// ---------------------------------------------------------------------------
// 2. Pure helper boundary tests.
// ---------------------------------------------------------------------------

void testPureHelpersAndConstants() {
  assert(simpleEntityKernelsVersion() >= 1);
  assert(kSimpleEntityGravity == 0.04);
  assert(kSimpleEntityAirDrag == 0.98);
  assert(kInfinitePickupDelay == 32767);
  assert(kInfiniteItemAge == -32768);
  assert(kItemDespawnAge == 6000);
  assert(kFallingBlockOutOfBoundsMaxTime == 100);
  assert(kFallingBlockMaxTime == 600);

  // applyItemFluidMovement: threshold at y < 0.06
  {
    Vec3 dm{2.0, 0.059, -4.0};
    applyItemFluidMovement(dm, 0.99);
    assert(approx(dm.x, 1.98));
    assert(approx(dm.y, 0.0595));
    assert(approx(dm.z, -3.96));
  }
  {
    Vec3 dm{2.0, 0.059999999, -4.0};
    applyItemFluidMovement(dm, 0.95);
    assert(approx(dm.x, 1.90));
    assert(dm.y == 0.059999999);
    assert(approx(dm.z, -3.80));
  }

  // isItemStackMergable boundary matrix
  assert(isItemStackMergable(false, 0, 0, 1, 64));
  assert(!isItemStackMergable(true, 0, 0, 1, 64));
  assert(!isItemStackMergable(false, kInfinitePickupDelay, 0, 1, 64));
  assert(isItemStackMergable(false, kInfinitePickupDelay - 1, 0, 1, 64));
  assert(!isItemStackMergable(false, 0, kInfiniteItemAge, 1, 64));
  assert(isItemStackMergable(false, 0, kInfiniteItemAge + 1, 1, 64));
  assert(!isItemStackMergable(false, 0, kItemDespawnAge, 1, 64));
  assert(isItemStackMergable(false, 0, kItemDespawnAge - 1, 1, 64));
  assert(!isItemStackMergable(false, 0, 0, 64, 64));
  assert(isItemStackMergable(false, 0, 0, 63, 64));
}

// ---------------------------------------------------------------------------
// 3. End-to-end mini physics world combining E1 + E2 + E3 + E4 (zero tuff_core).
// ---------------------------------------------------------------------------

struct MiniEntity;
struct MiniSpatialTraits;
using MiniBucket = EntitySectionBucketOf<MiniEntity, MiniSpatialTraits>;
using MiniSpatialStorage = EntitySectionStorageOf<MiniEntity, MiniSpatialTraits>;

struct MiniEntity {
  static constexpr std::uint32_t kInvalidIndex =
      std::numeric_limits<std::uint32_t>::max();

  enum class Kind { PrimedTnt, Item, FallingBlock };

  int id = 0;
  Kind kind = Kind::PrimedTnt;
  Vec3 position{};
  Vec3 oldPosition{};
  Vec3 deltaMovement{};
  double width = 0.98;
  double height = 0.98;
  bool onGround = false;
  bool noGravity = false;
  bool horizontalCollision = false;
  bool verticalCollision = false;
  bool verticalCollisionBelow = false;
  void setPos(Vec3 p) { position = p; }
  bool noPhysics = false;
  bool removed = false;
  int tickCount = 0;

  // Spatial binding (E3)
  std::uint64_t sectionKey = 0;
  MiniBucket *bucket = nullptr;
  std::uint32_t slotIndex = kInvalidIndex;

  // PrimedTnt state
  int fuse = 80;
  int explodeCount = 0;
  int fluidUpdateCount = 0;

  // ItemEntity state
  int itemId = 0;
  int itemCount = 0;
  int maxStackSize = 64;
  int pickupDelay = 0;
  int age = 0;
  int sleepCalls = 0;
  int moveCalls = 0;
  int mergeScans = 0;
  int hopperWakes = 0;
  int pushOutCalls = 0;

  // FallingBlockEntity state
  BlockState blockState = Blocks::AIR.defaultState();
  int fallTime = 0;
  bool dropItem = true;
  bool cancelDrop = false;
  int placedCount = 0;
  int droppedCount = 0;
  int brokenCalls = 0;
  std::vector<std::string> events{};

  bool isRemoved() const noexcept { return removed; }
  double distanceToSqr(Vec3 p) const noexcept {
    return (position - p).lengthSqr();
  }

  Aabb boundingBox() const noexcept {
    return Aabb::ofSize(position, width, height);
  }
};

struct MiniSpatialTraits {
  static void bindSlot(MiniEntity &entity, std::uint64_t sectionKey,
                       MiniBucket *bucket, std::uint32_t index) noexcept {
    entity.sectionKey = sectionKey;
    entity.bucket = bucket;
    entity.slotIndex = index;
  }

  static void updateSlotIndex(MiniEntity &entity,
                              std::uint32_t index) noexcept {
    entity.slotIndex = index;
  }

  static void clearSlotIfMatches(MiniEntity &entity,
                                 const MiniBucket *bucket) noexcept {
    if (entity.bucket == bucket) {
      entity.bucket = nullptr;
      entity.slotIndex = MiniEntity::kInvalidIndex;
    }
  }

  static void clearSlot(MiniEntity &entity) noexcept {
    entity.bucket = nullptr;
    entity.slotIndex = MiniEntity::kInvalidIndex;
  }

  static std::uint32_t slotIndex(const MiniEntity &entity) noexcept {
    return entity.slotIndex;
  }

  static EntitySpatialState captureState(const MiniEntity &entity) noexcept {
    EntitySpatialState state{};
    state.bounds = entity.boundingBox();
    state.posX = entity.position.x;
    state.posZ = entity.position.z;
    state.isActive = !entity.removed;
    state.isItem = (entity.kind == MiniEntity::Kind::Item);
    state.typeId = static_cast<std::uint16_t>(entity.kind);
    return state;
  }
};

class MiniPhysicsWorld {
public:
  int minYValue = -64;
  int maxYValue = 320;
  std::unordered_map<Pos, BlockState::Id, PosHash> blocks;
  std::vector<std::unique_ptr<MiniEntity>> storage;
  EntityTickListOf<MiniEntity> tickList;
  MiniSpatialStorage spatial;
  int nextId = 1;

  // BlockCollisionReader (E2)
  int minY() const noexcept { return minYValue; }
  int maxY() const noexcept { return maxYValue; }

  BlockState::Id blockStateIdAt(Pos pos) const noexcept {
    auto it = blocks.find(pos);
    return it == blocks.end() ? 0u : it->second;
  }

  VoxelShape collisionShapeAt(Pos, BlockState::Id stateId,
                              VoxelShape &scratch) const {
    const BlockState state = BlockState::fromId(stateId);
    if (state.isAir() || state.is(Blocks::WATER) || state.is(Blocks::TORCH) ||
        state.is(Blocks::MOVING_PISTON)) {
      return {};
    }
    scratch = VoxelShape{{0.0, 0.0, 0.0, 16.0, 16.0, 16.0}};
    return scratch;
  }

  void setBlock(Pos pos, const BlockState &state) {
    if (state.isAir())
      blocks.erase(pos);
    else
      blocks[pos] = state.id();
  }

  BlockState getBlock(Pos pos) const {
    return BlockState::fromId(blockStateIdAt(pos));
  }

  void fillFloor(int x0, int x1, int y, int z0, int z1,
                 const BlockState &state) {
    for (int x = x0; x <= x1; ++x)
      for (int z = z0; z <= z1; ++z)
        setBlock({x, y, z}, state);
  }

  MiniEntity &spawn(std::unique_ptr<MiniEntity> entity) {
    if (entity->id == 0)
      entity->id = nextId++;
    entity->oldPosition = entity->position;
    MiniEntity &ref = *entity;
    storage.push_back(std::move(entity));
    tickList.add(ref.id, &ref);
    spatial.addEntity(ref, entitySectionKey(ref.position));
    return ref;
  }

  std::vector<MiniEntity *> entitiesIn(const Aabb &box) const {
    return sim::entitiesIn(spatial, box,
                           [](const MiniEntity &e) { return !e.removed; });
  }

  void syncSpatialPosition(MiniEntity &e) {
    sim::syncEntitySection(spatial, e, e.bucket, e.sectionKey,
                           entitySectionKey(e.position));
  }

  void discardEntity(MiniEntity &e) {
    if (e.removed)
      return;
    e.removed = true;
    e.events.push_back("discard");
    if (e.bucket)
      spatial.removeFromBucket(e, e.sectionKey, e.bucket);
  }

  void moveEntity(MiniEntity &e, const Vec3 &movement) {
    struct Hooks {
      MiniPhysicsWorld &reader;
      MiniEntity &body;
      Vec3 limitPistonMovement(Vec3 v) { return v; }
      Vec3 stuckMultiplier() const { return {}; }
      void clearStuck() {}
      Vec3 collide(Vec3 v) {
        return resolveEntityCollision(reader, body.boundingBox(), v, 0.0f,
                                      body.onGround);
      }
      bool authoritative() const { return true; }
      void updateGround(bool ground, Vec3) { body.onGround = ground; }
      void checkFallDamage(double) {}
      void afterCollision(bool hit, Vec3) {
        if (hit)
          body.deltaMovement.y = 0.0;
      }
      float speedFactor() const { return 1.0f; }
    };
    sim::moveEntity(e, movement, false, Hooks{*this, e});
    syncSpatialPosition(e);
  }

  void mergeItemsFor(MiniEntity &self) {
    ++self.mergeScans;
    if (!isItemStackMergable(self.removed, self.pickupDelay, self.age,
                             self.itemCount, self.maxStackSize)) {
      return;
    }
    const Aabb queryBox = self.boundingBox().inflate(0.5, 0.0, 0.5);
    sim::visitEntitiesInFlags(
        spatial, queryBox, static_cast<std::uint8_t>(EntitySectionFlag::Item),
        [&](MiniEntity &candidate) {
          MiniEntity *other = &candidate;
          if (other == &self || other->removed ||
              other->itemId != self.itemId ||
              !isItemStackMergable(other->removed, other->pickupDelay,
                                   other->age, other->itemCount,
                                   other->maxStackSize) ||
              self.itemCount + other->itemCount > other->maxStackSize)
            return true;
          MiniEntity *to = (other->itemCount < self.itemCount) ? &self : other;
          MiniEntity *from = (to == &self) ? other : &self;
          const int delta = std::min(
              std::min(to->maxStackSize, 64) - to->itemCount, from->itemCount);
          to->itemCount += delta;
          from->itemCount -= delta;
          to->pickupDelay = std::max(to->pickupDelay, from->pickupDelay);
          to->age = std::min(to->age, from->age);
          if (from->itemCount <= 0)
            discardEntity(*from);
          return !self.removed;
        });
  }

  struct WorldTickHooks;
  void stepTick();
};

static_assert(BlockCollisionReader<MiniPhysicsWorld>);

struct MiniPhysicsWorld::WorldTickHooks {
  struct PreToken {
    int id = 0;
  };

  MiniPhysicsWorld &world;
  std::vector<int> toRemoveFromTickList;

  void onPassBegin() {}
  void onPassEnd() noexcept {}
  void onPassSweep() {
    for (int id : toRemoveFromTickList)
      world.tickList.remove(id);
  }
  bool isRemoved(const MiniEntity &e) const { return e.removed; }
  bool isFrozen(const MiniEntity &) const { return false; }
  bool canCheckDespawn(const MiniEntity &) const { return true; }
  void checkDespawn(MiniEntity &) {}
  bool canTickEntity(const MiniEntity &) const { return true; }
  bool shouldSkipBecauseRiding(MiniEntity &) { return false; }
  PreToken capturePreTickState(const MiniEntity &e) const { return {e.id}; }
  void prepareTick(MiniEntity &e) { ++e.tickCount; }

  void tickEntity(MiniEntity &e) {
    switch (e.kind) {
    case MiniEntity::Kind::PrimedTnt: {
      struct LocalTntHooks {
        MiniPhysicsWorld &w;
        MiniEntity &self;
        void handlePortal() {}
        bool isNoGravity() const { return self.noGravity; }
        Vec3 &deltaMovement() { return self.deltaMovement; }
        void move(const Vec3 &mv) { w.moveEntity(self, mv); }
        void applyEffectsFromBlocks() {}
        bool isOnGround() const { return self.onGround; }
        int decrementFuse() { return --self.fuse; }
        void discard() { w.discardEntity(self); }
        void explode() {
          ++self.explodeCount;
          self.events.push_back("explode");
        }
        void updateFluidInteraction() { ++self.fluidUpdateCount; }
      };
      static_assert(PrimedTntStepHooks<LocalTntHooks>);
      stepPrimedTnt(LocalTntHooks{world, e});
      break;
    }
    case MiniEntity::Kind::Item: {
      struct LocalItemHooks {
        MiniPhysicsWorld &w;
        MiniEntity &self;
        bool isItemEmpty() const { return self.itemCount <= 0; }
        void discard() { w.discardEntity(self); }
        void baseTick() {}
        bool isRemoved() const { return self.removed; }
        int &pickupDelay() { return self.pickupDelay; }
        Vec3 captureOldPosition() {
          self.oldPosition = self.position;
          return self.oldPosition;
        }
        FluidDepths fluidDepths() const {
          return w.getBlock({collisionFloorToInt(self.position.x),
                             collisionFloorToInt(self.position.y),
                             collisionFloorToInt(self.position.z)})
              .is(Blocks::WATER) ? FluidDepths{1.0, 0.0} : FluidDepths{};
        }
        bool isNoGravity() const { return self.noGravity; }
        Vec3 &deltaMovement() { return self.deltaMovement; }
        bool refreshNoPhysics() {
          self.noPhysics =
              hasBlockCollision(w, self.boundingBox().deflate(1.0e-7));
          return self.noPhysics;
        }
        void pushOutOfBlocks() { ++self.pushOutCalls; }
        bool isOnGround() const { return self.onGround; }
        int tickCount() const { return self.tickCount; }
        int entityId() const { return self.id; }
        void applyEffectsFromBlocksForLastMovements() { ++self.sleepCalls; }
        void move(const Vec3 &mv) {
          ++self.moveCalls;
          w.moveEntity(self, mv);
        }
        Vec3 position() const { return self.position; }
        void onPositionMoved(const Vec3 &) { ++self.hopperWakes; }
        void applyEffectsFromBlocks() {}
        double groundFriction() const {
          const Pos below{collisionFloorToInt(self.position.x),
                          collisionFloorToInt(self.position.y - 0.500001),
                          collisionFloorToInt(self.position.z)};
          return w.getBlock(below).is(Blocks::BLUE_ICE) ? 0.989 : 0.6;
        }
        bool isMergable() const {
          return isItemStackMergable(self.removed, self.pickupDelay, self.age,
                                     self.itemCount, self.maxStackSize);
        }
        void mergeWithNeighbours() { w.mergeItemsFor(self); }
        int &age() { return self.age; }
        void updateFluidInteraction() { ++self.fluidUpdateCount; }
      };
      static_assert(ItemEntityStepHooks<LocalItemHooks>);
      stepItemEntity(LocalItemHooks{world, e});
      break;
    }
    case MiniEntity::Kind::FallingBlock: {
      struct LocalFallingHooks {
        MiniPhysicsWorld &w;
        MiniEntity &self;
        bool isBlockStateAir() const { return self.blockState.isAir(); }
        void discard() { w.discardEntity(self); }
        void handlePortal() {}
        int incrementTime() { return ++self.fallTime; }
        bool isNoGravity() const { return self.noGravity; }
        Vec3 &deltaMovement() { return self.deltaMovement; }
        void move(const Vec3 &mv) { w.moveEntity(self, mv); }
        void applyEffectsFromBlocks() {}
        bool skipLanding() const { return self.removed; }
        Vec3 position() const { return self.position; }
        bool checkConcreteWaterContact(Pos &) { return false; }
        bool isOnGround() const { return self.onGround; }
        int minY() const { return w.minY(); }
        int maxY() const { return w.maxY(); }
        void dropIfAllowed() {
          if (self.dropItem) {
            ++self.droppedCount;
            self.events.push_back("dropIfAllowed");
          }
        }
        BlockState getBlock(const Pos &pos) const { return w.getBlock(pos); }
        bool isCancelDrop() const { return self.cancelDrop; }
        bool canPlaceAt(const Pos &pos, const BlockState &current,
                        bool) const {
          return falling::canPlace(
              w, pos, current, false,
              [](BlockState s) { return s.isAir() || s.is(Blocks::WATER); },
              [](BlockState s) { return s.is(Blocks::FIRE); }, [] { return true; });
        }
        bool placeLandedBlock(const Pos &pos, const BlockState &) {
          w.setBlock(pos, self.blockState);
          ++self.placedCount;
          self.events.push_back("placeLandedBlock");
          return true;
        }
        void onLanded(const Pos &, const BlockState &) {
          self.events.push_back("onLanded");
        }
        bool shouldDropItem() const { return self.dropItem; }
        void onBrokenAfterFall(const Pos &) {
          ++self.brokenCalls;
          self.events.push_back("onBrokenAfterFall");
        }
        void dropItemNow() {
          ++self.droppedCount;
          self.events.push_back("dropItemNow");
        }
        void onCancelDropBeforeDiscard(const Pos &) {
          self.events.push_back("onCancelDropBeforeDiscard");
        }
      };
      static_assert(FallingBlockStepHooks<LocalFallingHooks>);
      stepFallingBlock(LocalFallingHooks{world, e});
      break;
    }
    }
  }

  void syncEntityData(MiniEntity &) {}
  void afterRootTick(MiniEntity &, const PreToken &) {}
  int entityId(const MiniEntity &e) const { return e.id; }
  bool isExemptFromTickListGate(const MiniEntity &) const { return false; }
  bool isRidingVehicle(const MiniEntity &, const MiniEntity &) const {
    return false;
  }
  void stopRiding(MiniEntity &) {}
  void rideTickEntity(MiniEntity &) {}
  void afterPassengerTick(MiniEntity &, const PreToken &) {}
  template <class Visitor> void forEachPassenger(MiniEntity &, Visitor &&) {}
};

void MiniPhysicsWorld::stepTick() {
  WorldTickHooks hooks{*this, {}};
  static_assert(EntityTickPassHooks<WorldTickHooks, MiniEntity>);
  runEntityTickPass(tickList, hooks);
  for (const auto &e : storage) {
    if (e && e->removed && tickList.contains(e->id))
      tickList.remove(e->id);
  }
}

// A sparse host with no World, grid, storage services or entity hierarchy.
void testIndependentMotion() {
  MiniPhysicsWorld world;
  struct StaticReader {} reader;
  assert(faceSturdyT(reader, {}, Blocks::STONE.defaultState(), Direction::Up));
  bool rejected = false;
  try {
    (void)collisionShapeT(reader, {}, Blocks::MOVING_PISTON.defaultState());
  } catch (const std::logic_error &) {
    rejected = true;
  }
  assert(rejected);
  assert(collisionShapeT(world, {}, Blocks::MOVING_PISTON.defaultState()).empty());
  struct Cart {
    Vec3 position{0.5, 5.0625, 0.5}, oldPosition = position;
    Vec3 deltaMovement{0.2, 0, 0};
    bool onRails = false, onGround = false, flipped = false;
    float yaw = 0, oldYaw = 0, pitch = 0;
    double fallDistance = 1;
    int effects = 0;
    bool isNoGravity() const { return false; }
    void setPos(double x, double y, double z) { position = {x, y, z}; }
    void move(MiniPhysicsWorld &, Vec3 v) { position += v; }
    void applyEffectsFromBlocks(MiniPhysicsWorld &) { ++effects; }
  } cart;
  const Pos rail{0, 5, 0};
  world.setBlock(rail, Blocks::ACTIVATOR_RAIL.defaultState()
                           .with("shape", "east_west").with("powered", "true"));
  int activations = 0, contacts = 0;
  auto step = [&] {
    minecart_sim::stepDefault(
        world, cart, [] { return false; }, [] { return 0.4; },
        [](Vec3 v) { return minecart_sim::naturalSlowdown(v, false, false, false); },
        1.0, [&](Pos p, bool powered) {
          assert(p == rail && powered && cart.effects == 0);
          ++activations;
        }, [&] { assert(cart.effects == ++contacts); });
  };
  step();
  assert(cart.onRails && approx(cart.position.x, 0.7));
  assert(approx(cart.deltaMovement.x, 0.192) && cart.fallDistance == 0);
  world.setBlock(rail, Blocks::AIR.defaultState());
  step();
  assert(!cart.onRails && contacts == 2 && activations == 1);
  assert(approx(cart.position.y, 5.0625 - 0.04));
  Cart other;
  other.position = cart.position + Vec3{1.0, 0, 0};
  const auto impulse = minecart_sim::pushImpulse(cart.position, other.position);
  assert(impulse);
  cart.deltaMovement = other.deltaMovement = {};
  cart.yaw = 0;
  minecart_sim::pushCarts(cart, &other, *impulse, false, false, false,
      [](Cart &c, double x, double y, double z) { c.deltaMovement += Vec3{x,y,z}; });
  assert(cart.deltaMovement.x < 0 && cart.deltaMovement.x == -other.deltaMovement.x);

  world.setBlock(rail, Blocks::WATER.defaultState());
  world.setBlock({1, 5, 0}, Blocks::WATER.defaultState().with("level", "4"));
  const auto fluids = sim::sampleFluids<true>(world, {0.1,5.2,0.1,0.9,6,0.9});
  Vec3 motion{};
  fluids[0].push(motion, 0.014);
  assert(fluids[0].height > 0.6 && fluids[1].height == 0);
  assert(approx(motion.x, 0.014));
  Pos hit{0, 4, 0};
  assert(falling::waterContact(world, hit, true, 4.0,
                               [&] { return std::optional{rail}; }));
  assert(hit == rail);
  world.setBlock({0, 4, 0}, Blocks::STONE.defaultState());
  assert((sim::supportingBlock(world, {0.9,4.999999,0,1.1,5,1},
                               {1.01,5,0.5}) == Pos{0,4,0}));
}

void testItemMergeCapacityGate() {
  struct Stack {
    int count;
    mutable int limits = 0, comparisons = 0;
    int maxStackSize() const { ++limits; return 64; }
    bool isSameItemSameComponents(const Stack &) const {
      ++comparisons;
      return true;
    }
  };
  for (int count : {40, 63}) {
    Stack a{count}, b{count};
    int da = 1, db = 2, aa = 3, ab = 4;
    const ItemMergeView first{a, da, aa}, second{b, db, ab};
    assert(mergeItemStacks(first, second, true) == MergeTarget::None);
    assert(a.comparisons == 0 && a.limits == 0 && b.limits == 1);
    assert(a.count == count && b.count == count);
    assert(da == 1 && db == 2 && aa == 3 && ab == 4);
    a.count = 64 - count;
    assert(mergeItemStacks(first, second, true, b.maxStackSize()) ==
           MergeTarget::Second);
    assert(a.comparisons == 1 && a.limits == 0 && b.limits == 2);
    assert(a.count == 0 && b.count == 64);
  }
}

void testIndependentItemsAndTnt() {
  ItemStack a(Items::STONE, 3), b(Items::STONE, 3);
  int da = 1, db = 7, aa = 9, ab = 12;
  auto merge = [&](bool sameOwner) {
    return mergeItemStacks(ItemMergeView{a, da, aa}, ItemMergeView{b, db, ab},
                           sameOwner);
  };
  assert(merge(false) == MergeTarget::None && a.count == 3);
  assert(merge(true) == MergeTarget::Second && a.count == 0 && b.count == 6);
  assert(db == 7 && ab == 9);
  struct Random {
    double nextDouble() { return 0.0; }
    int nextInt(int bound) { return bound - 1; }
  } random;
  assert(initialTntMotion(random).z == -0.02);
  // Java 26.1 PrimedTnt with a fixed sample. At half a turn the float
  // rounding of 2*pi produces a small but nonzero X velocity.
  struct FixedSample {
    double value;
    int draws = 0;
    double nextDouble() { ++draws; return value; }
  } half{0.5}, sample{0.7318635901975455};
  const Vec3 aHalfTurn = initialTntMotion(half);
  assert(half.draws == 1);
  assert(std::abs(aHalfTurn.x - 1.7484556000744949e-9) < 1e-20);
  assert(aHalfTurn.y == 0.20000000298023224);
  assert(std::abs(aHalfTurn.z - 0.019999999999999924) < 1e-16);
  const Vec3 sampled = initialTntMotion(sample);
  assert(sample.draws == 1);
  assert(std::abs(sampled.x - 0.019870284645363376) < 1e-16);
  assert(std::abs(sampled.z - 0.0022741565716186867) < 1e-16);
  assert(chainedTntFuse(random, 80) == 29);
  assert(approx(tntExplosionCenter({1,2,3}, 0.98).y, 2.06125));
}

void testIndependentExplosion() {
  MiniPhysicsWorld world;
  auto &tnt = world.spawn(std::make_unique<MiniEntity>());
  tnt.position = {0.5, 64.25, 0.5};
  world.syncSpatialPosition(tnt);
  const Vec3 center = tntExplosionCenter(tnt.position, tnt.height);
  world.setBlock({1, 64, 0}, Blocks::STONE.defaultState());
  auto drop = [&](double x) -> MiniEntity & {
    auto item = std::make_unique<MiniEntity>();
    item->kind = MiniEntity::Kind::Item;
    item->width = item->height = 0.25;
    item->position = {x, 64.25, 0.5};
    return world.spawn(std::move(item));
  };
  auto &exposed = drop(-1.5);
  auto &shielded = drop(2.5);
  world.discardEntity(drop(0.75));
  drop(9.0); // Inside the search box but beyond the blast radius.

  const auto stone = world.getBlock({1, 64, 0});
  const auto resistance = explosion::defaultResistance(
      stone, explosion::hasFluid(stone));
  assert(resistance == 6.0f);
  explosion::Ray ray(center, explosion::explosionSteps().front(), 4.0f, 0.5f);
  ray.power -= explosion::resistanceLoss(resistance);
  ray.advance();
  assert(approx(ray.power, 1.885, 1.0e-5));

  const ItemStack stack(Items::STONE, 1);
  assert(sim::canDamageItem(stack, sim::matchesExplosionDamage));
  assert(!sim::canDamageItem(ItemStack(Items::NETHER_STAR, 1),
                             sim::matchesExplosionDamage));
  int visits = 0;
  explosion::visitTargets(world, &tnt, center, 4.0f,
      [&](MiniEntity *target, double distance, double diameter) {
        ++visits;
        const explosion::ExposureSamples samples(target->boundingBox());
        const double exposure = samples.visibleFraction([&](Vec3 from) {
          return explosion::traverseSegment(from, center, [&](int x, int y, int z) {
            return world.getBlock({x, y, z}).is(Blocks::STONE);
          });
        });
        const auto impact = explosion::entityImpact(distance, exposure, diameter);
        const int health = sim::itemHealthAfterDamage(5, impact.damage);
        if (target == &exposed) {
          assert(exposure == 1.0 && impact.power > 0 && health <= 0);
          world.discardEntity(*target);
          drop(-1.0); // A newly spawned drop must miss this blast.
        } else {
          assert(target == &shielded);
          assert(exposure == 0.0 && impact.power == 0 && health == 4);
        }
      });
  assert(visits == 2 && exposed.removed && !shielded.removed);
}

void testPrimedTntEndToEnd() {
  MiniPhysicsWorld world;
  world.fillFloor(0, 16, 64, 0, 16, Blocks::STONE.defaultState());

  auto tntPtr = std::make_unique<MiniEntity>();
  tntPtr->kind = MiniEntity::Kind::PrimedTnt;
  tntPtr->position = {8.5, 65.02, 8.5};
  tntPtr->deltaMovement = {0.1, 0.0, 0.0};
  tntPtr->fuse = 10;
  MiniEntity &tnt = world.spawn(std::move(tntPtr));

  // Tick 1: starts at 65.05, gravity -> -0.04, hits stone top (65.0) -> onGround = true,
  // moveEntity zeroes deltaMovement.y on collision, then *0.98 -> x = 0.098,
  // then onGround multiply(0.7, -0.5, 0.7) -> x = 0.0686, y = 0.0.
  world.stepTick();
  assert(tnt.onGround);
  assert(approx(tnt.position.y, 65.0));
  assert(approx(tnt.position.x, 8.6));
  assert(approx(tnt.deltaMovement.x, 0.1 * 0.98 * 0.7));
  assert(approx(tnt.deltaMovement.y, 0.0));
  assert(tnt.fuse == 9);
  assert(tnt.fluidUpdateCount == 1);
  assert(!tnt.removed);

  // Also test mid-air free-fall (no ground collision) + rebound math.
  auto airTntPtr = std::make_unique<MiniEntity>();
  airTntPtr->kind = MiniEntity::Kind::PrimedTnt;
  airTntPtr->position = {2.5, 70.0, 2.5};
  airTntPtr->deltaMovement = {0.0, 0.0, 0.0};
  airTntPtr->fuse = 3;
  MiniEntity &airTnt = world.spawn(std::move(airTntPtr));

  world.stepTick();
  assert(!airTnt.onGround);
  assert(approx(airTnt.position.y, 69.96));
  assert(approx(airTnt.deltaMovement.y, -0.04 * 0.98));
  assert(airTnt.fuse == 2);
  assert(airTnt.fluidUpdateCount == 1);

  // Tick remaining fuse down to 0 on airTnt -> must discard() BEFORE explode().
  world.stepTick(); // airTnt fuse=1
  assert(airTnt.fuse == 1 && !airTnt.removed && airTnt.fluidUpdateCount == 2);
  world.stepTick(); // airTnt fuse=0 -> discard + explode
  assert(airTnt.fuse == 0);
  assert(airTnt.removed);
  assert(airTnt.explodeCount == 1);
  assert(airTnt.fluidUpdateCount == 2);
  assert((airTnt.events == std::vector<std::string>{"discard", "explode"}));
  assert(!world.tickList.contains(airTnt.id));

  // Finish tnt fuse -> discards and explodes on 10th tick total.
  for (int i = 0; i < 6; ++i)
    world.stepTick();
  assert(tnt.fuse == 0 && tnt.removed && tnt.explodeCount == 1);
  assert(tnt.fluidUpdateCount == 9);
  assert(world.tickList.empty());
  assert(world.spatial.empty());
}

void testItemEntityEndToEnd() {
  MiniPhysicsWorld world;
  world.fillFloor(0, 16, 64, 0, 16, Blocks::STONE.defaultState());
  world.setBlock({12, 65, 12}, Blocks::WATER.defaultState());

  // Item A: drops from y=65.04 onto stone top at 65.0, then enters sleep branch.
  auto aPtr = std::make_unique<MiniEntity>();
  aPtr->id = 2; // tickCount starts 0 -> becomes 1 on first tick; (1 + 2) % 4 == 3 != 0
  aPtr->kind = MiniEntity::Kind::Item;
  aPtr->width = 0.25;
  aPtr->height = 0.25;
  aPtr->position = {4.2, 65.02, 4.2};
  aPtr->itemId = 1;
  aPtr->itemCount = 3;
  aPtr->pickupDelay = 2;
  MiniEntity &a = world.spawn(std::move(aPtr));

  // Item B: sitting stationary nearby on the same floor, different section? No, same section,
  // ready to merge when Item A runs its merge scan.
  auto bPtr = std::make_unique<MiniEntity>();
  bPtr->id = 4;
  bPtr->kind = MiniEntity::Kind::Item;
  bPtr->width = 0.25;
  bPtr->height = 0.25;
  bPtr->position = {4.3, 65.0, 4.3};
  bPtr->onGround = true;
  bPtr->itemId = 1;
  bPtr->itemCount = 5;
  bPtr->pickupDelay = 50;
  MiniEntity &b = world.spawn(std::move(bPtr));

  // Tick 1: Item A falls onto y=65.0, wakes hopper watchers, decrements pickupDelay 2->1.
  // Item B is on ground with horizontalDistanceSqr() == 0, (1 + 4) % 4 == 1 != 0 -> sleep!
  world.stepTick();
  assert(a.pickupDelay == 1);
  assert(a.onGround);
  assert(approx(a.position.y, 65.0));
  assert(a.hopperWakes == 1);
  assert(a.moveCalls == 1);
  assert(b.sleepCalls == 1);
  assert(b.moveCalls == 0);

  // Tick 2: Item A moved block? y was floor(65.04)=65 -> floor(65.0)=65 (same block!).
  // Wait: let's also verify movedBlock rate == 2 on a moving item below.
  // On tick 2: Item A is now on ground with dm=(0,0,0), (2 + 2) % 4 == 0 -> wakes & moves!
  // On tick 3: (3 + 2) % 4 == 1 -> sleeps!
  world.stepTick();
  assert(a.moveCalls == 2 && a.sleepCalls == 0);
  world.stepTick();
  assert(a.moveCalls == 2 && a.sleepCalls == 1);

  // Test movedBlock -> rate == 2 vs stationary -> rate == 40, plus E3 spatial merge!
  // Spawn Item C moving across block boundary from x=8.95 to x=9.05 on tick 2.
  auto cPtr = std::make_unique<MiniEntity>();
  cPtr->id = 6;
  cPtr->kind = MiniEntity::Kind::Item;
  cPtr->width = 0.25;
  cPtr->height = 0.25;
  cPtr->position = {8.95, 65.0, 8.5};
  cPtr->deltaMovement = {0.1, 0.0, 0.0};
  cPtr->onGround = true;
  cPtr->itemId = 2;
  cPtr->itemCount = 10;
  MiniEntity &c = world.spawn(std::move(cPtr));

  auto dPtr = std::make_unique<MiniEntity>();
  dPtr->id = 7;
  dPtr->kind = MiniEntity::Kind::Item;
  dPtr->width = 0.25;
  dPtr->height = 0.25;
  dPtr->position = {9.05, 65.0, 8.5};
  dPtr->onGround = true;
  dPtr->itemId = 2;
  dPtr->itemCount = 12;
  MiniEntity &d = world.spawn(std::move(dPtr));

  // Tick 1 for C: tickCount=1 (1 % 2 != 0 -> no merge scan)
  world.stepTick();
  assert(c.mergeScans == 0);
  // Tick 2 for C: crosses block x=8 -> x=9 on this tick, tickCount=2 (2 % 2 == 0) -> merges with D!
  c.position.x = 8.95;
  c.deltaMovement.x = 0.1;
  world.syncSpatialPosition(c);
  world.stepTick();
  assert(c.mergeScans == 1);
  // Larger count keeps stack (d had 12 > c's 10), so d becomes 22 and c is discarded!
  assert(d.itemCount == 22);
  assert(c.removed);
  assert(!world.tickList.contains(c.id));

  // Stationary item A & B merge at tickCount == 40 via E3 spatial bucket query.
  for (int step = 0; step < 50 && !a.removed && !b.removed; ++step)
    world.stepTick();
  assert(a.mergeScans >= 1 || b.mergeScans >= 1);
  assert((a.removed && b.itemCount == 8) || (b.removed && a.itemCount == 8));
  MiniEntity &mergedAB = a.removed ? b : a;
  assert(mergedAB.pickupDelay == 10); // max(0, 10)

  // Water buoyancy test: item in WATER block at (12, 65, 12).
  auto wPtr = std::make_unique<MiniEntity>();
  wPtr->id = 50;
  wPtr->kind = MiniEntity::Kind::Item;
  wPtr->itemId = 77;
  wPtr->itemCount = 1;
  wPtr->width = 0.25;
  wPtr->height = 0.25;
  wPtr->position = {12.5, 65.5, 12.5};
  wPtr->deltaMovement = {0.2, 0.0, 0.0};
  MiniEntity &waterItem = world.spawn(std::move(wPtr));

  world.stepTick();
  // Water movement: dm.y += 5.0e-4, dm.x *= 0.99; then air drag * 0.98!
  assert(waterItem.deltaMovement.y == 5.0e-4f * 0.98);
  assert(waterItem.deltaMovement.x == 0.2 * 0.99f * 0.98f);

  // Despawn at age >= 6000.
  auto oldPtr = std::make_unique<MiniEntity>();
  oldPtr->id = 51;
  oldPtr->kind = MiniEntity::Kind::Item;
  oldPtr->width = 0.25;
  oldPtr->height = 0.25;
  oldPtr->position = {2.5, 65.0, 2.5};
  oldPtr->onGround = true;
  oldPtr->itemId = 99;
  oldPtr->itemCount = 1;
  oldPtr->age = 5998;
  MiniEntity &oldItem = world.spawn(std::move(oldPtr));

  world.stepTick(); // age 5999
  assert(!oldItem.removed);
  world.stepTick(); // age 6000 -> discard
  assert(oldItem.age == 6000);
  assert(oldItem.removed);
}

void testFallingBlockEndToEnd() {
  MiniPhysicsWorld world;
  world.fillFloor(0, 16, 64, 0, 16, Blocks::STONE.defaultState());
  world.setBlock({6, 65, 6}, Blocks::TORCH.defaultState());
  world.setBlock({10, 65, 10}, Blocks::MOVING_PISTON.defaultState());

  // 1) Normal SAND landing at (2, 65, 2)
  auto sandPtr = std::make_unique<MiniEntity>();
  sandPtr->kind = MiniEntity::Kind::FallingBlock;
  sandPtr->position = {2.5, 65.2, 2.5};
  sandPtr->blockState = Blocks::SAND.defaultState();
  MiniEntity &sand = world.spawn(std::move(sandPtr));

  for (int i = 0; i < 6 && !sand.removed; ++i)
    world.stepTick();
  assert(sand.removed);
  assert(sand.placedCount == 1);
  assert(sand.droppedCount == 0);
  assert(world.getBlock({2, 65, 2}).is(Blocks::SAND));
  assert((sand.events ==
          std::vector<std::string>{"placeLandedBlock", "discard", "onLanded"}));

  // 2) Landing on non-replaceable TORCH -> breaks & drops item
  auto blockedPtr = std::make_unique<MiniEntity>();
  blockedPtr->kind = MiniEntity::Kind::FallingBlock;
  blockedPtr->position = {6.5, 65.02, 6.5};
  blockedPtr->blockState = Blocks::SAND.defaultState();
  MiniEntity &blocked = world.spawn(std::move(blockedPtr));

  world.stepTick();
  assert(blocked.removed);
  assert(blocked.placedCount == 0);
  assert(blocked.brokenCalls == 1);
  assert(blocked.droppedCount == 1);
  assert(world.getBlock({6, 65, 6}).is(Blocks::TORCH));
  assert((blocked.events == std::vector<std::string>{
                                "discard", "onBrokenAfterFall", "dropItemNow"}));

  // 3) Landing inside MOVING_PISTON -> neither placed nor discarded
  auto pistonPtr = std::make_unique<MiniEntity>();
  pistonPtr->kind = MiniEntity::Kind::FallingBlock;
  pistonPtr->position = {10.5, 65.02, 10.5};
  pistonPtr->blockState = Blocks::SAND.defaultState();
  MiniEntity &inPiston = world.spawn(std::move(pistonPtr));

  world.stepTick();
  assert(!inPiston.removed);
  assert(inPiston.onGround);
  assert(inPiston.placedCount == 0);
  assert(inPiston.droppedCount == 0);
  assert(world.getBlock({10, 65, 10}).is(Blocks::MOVING_PISTON));

  // 4) Out-of-bounds void fall: fallTime > 100 and pos.y <= minY (-64)
  auto voidPtr = std::make_unique<MiniEntity>();
  voidPtr->kind = MiniEntity::Kind::FallingBlock;
  voidPtr->position = {14.5, -64.5, 14.5};
  voidPtr->blockState = Blocks::SAND.defaultState();
  voidPtr->fallTime = 100;
  MiniEntity &voidBlock = world.spawn(std::move(voidPtr));

  world.stepTick();
  assert(voidBlock.fallTime == 101);
  assert(voidBlock.removed);
  assert(voidBlock.droppedCount == 1);
  assert((voidBlock.events ==
          std::vector<std::string>{"dropIfAllowed", "discard"}));

  // 5) cancelDrop path exact call order
  auto cancelPtr = std::make_unique<MiniEntity>();
  cancelPtr->kind = MiniEntity::Kind::FallingBlock;
  cancelPtr->position = {12.5, 65.02, 4.5};
  cancelPtr->blockState = Blocks::SAND.defaultState();
  cancelPtr->cancelDrop = true;
  MiniEntity &cancelled = world.spawn(std::move(cancelPtr));

  world.stepTick();
  assert(cancelled.removed);
  assert(cancelled.placedCount == 0);
  assert(cancelled.droppedCount == 0);
  assert(cancelled.brokenCalls == 1);
  assert((cancelled.events ==
          std::vector<std::string>{"onCancelDropBeforeDiscard", "discard",
                                   "onBrokenAfterFall"}));
}

void testReviewRegressionInstantiationsAndBranches() {
  // P2-1: Actually instantiate all three step kernels with strict const-ref hooks.
  {
    StrictPrimedTntHooks tntHooks{};
    stepPrimedTnt(tntHooks);
    StrictItemEntityHooks itemHooks{};
    stepItemEntity(itemHooks);
    StrictFallingBlockHooks fbHooks{};
    stepFallingBlock(fbHooks);
  }

  // Both hosts supply depths. The widened Java float is the strict boundary.
  {
    auto velocity = [](FluidDepths depths, bool disabled = false) {
      StrictItemEntityHooks h;
      h.depths = depths;
      h.disabled = disabled;
      h.dm.x = 1;
      stepItemEntity(h);
      return h.dm;
    };
    constexpr double limit = 0.1f;
    const double wet = std::nextafter(limit, 1.0);
    assert(velocity({limit, limit}).y == -0.04 * 0.98);
    assert(velocity({limit, 0}, true).y == 0.0);
    assert(velocity({wet, wet}).x == double(0.99f) * 0.98f);
    assert(velocity({limit, wet}).x == double(0.95f) * 0.98f);
    assert(velocity({0, wet}, true).y == double(5.0e-4f) * 0.98);
  }

  // P2-5 (TNT): non-zero downward velocity rebound on ground -> y * 0.98 * -0.5.
  {
    struct ReboundTntHooks {
      Vec3 dm{0.1, -0.2, 0.0};
      int fuse = 5;
      bool onGround = false;
      void handlePortal() {}
      bool isNoGravity() const { return true; }
      Vec3 &deltaMovement() { return dm; }
      void move(const Vec3 &) { onGround = true; }
      void applyEffectsFromBlocks() {}
      bool isOnGround() const { return onGround; }
      int decrementFuse() { return --fuse; }
      void discard() {}
      void explode() {}
      void updateFluidInteraction() {}
    };
    ReboundTntHooks h{};
    stepPrimedTnt(h);
    assert(approx(h.dm.y, -0.2 * 0.98 * -0.5));
    assert(approx(h.dm.x, 0.1 * 0.98 * 0.7));
  }

  // P2-5 (FallingBlock): concrete water contact mutating landing Pos + failed placeLandedBlock drop path.
  {
    struct ConcreteAndFailedPlaceHooks {
      Vec3 dm{0.0, -0.1, 0.0};
      Vec3 pos{5.5, 70.5, 5.5};
      int time = 0;
      bool removed = false;
      bool failPlace = false;
      Pos concreteTarget{5, 68, 5};
      Pos observedPlacePos{};
      std::vector<std::string> trace;

      bool isBlockStateAir() const { return false; }
      void discard() {
        removed = true;
        trace.push_back("discard");
      }
      void handlePortal() {}
      int incrementTime() { return ++time; }
      bool isNoGravity() const { return true; }
      Vec3 &deltaMovement() { return dm; }
      void move(const Vec3 &) {}
      void applyEffectsFromBlocks() {}
      bool skipLanding() const { return removed; }
      Vec3 position() const { return pos; }
      bool checkConcreteWaterContact(Pos &p) {
        p = concreteTarget;
        return true;
      }
      bool isOnGround() const { return false; }
      int minY() const { return -64; }
      int maxY() const { return 320; }
      void dropIfAllowed() {}
      BlockState getBlock(const Pos &) const { return Blocks::WATER.defaultState(); }
      bool isCancelDrop() const { return false; }
      bool canPlaceAt(const Pos &, const BlockState &, bool stuckInWater) const {
        assert(stuckInWater);
        return true;
      }
      bool placeLandedBlock(const Pos &p, const BlockState &) {
        observedPlacePos = p;
        trace.push_back("place");
        return !failPlace;
      }
      void onLanded(const Pos &p, const BlockState &) {
        assert(p == concreteTarget);
        trace.push_back("onLanded");
      }
      bool shouldDropItem() const { return true; }
      void onBrokenAfterFall(const Pos &p) {
        assert(p == concreteTarget);
        trace.push_back("onBrokenAfterFall");
      }
      void dropItemNow() { trace.push_back("dropItemNow"); }
      void onCancelDropBeforeDiscard(const Pos &) {}
    };

    ConcreteAndFailedPlaceHooks ok{};
    stepFallingBlock(ok);
    assert(ok.removed);
    assert(ok.observedPlacePos == ok.concreteTarget);
    assert((ok.trace == std::vector<std::string>{"place", "discard", "onLanded"}));

    ConcreteAndFailedPlaceHooks failed{};
    failed.failPlace = true;
    stepFallingBlock(failed);
    assert(failed.removed);
    assert((failed.trace == std::vector<std::string>{"place", "discard",
                                                     "onBrokenAfterFall",
                                                     "dropItemNow"}));
  }
}

void testSectionTracking() {
  MiniPhysicsWorld world;
  auto &a = world.spawn(std::make_unique<MiniEntity>());
  auto &b = world.spawn(std::make_unique<MiniEntity>());
  const auto origin = a.sectionKey;
  const auto initialSlot = a.slotIndex;
  a.noPhysics = true;
  world.moveEntity(a, {4, 3, 6});
  assert(a.slotIndex == initialSlot && a.sectionKey == origin);
  assert(a.bucket->posXZ[initialSlot].x == 4);
  assert(a.bucket->posXZ[initialSlot].z == 6);
  assert(world.entitiesIn(a.boundingBox()) == std::vector<MiniEntity *>{&a});

  // A stale index must not corrupt the other entity or reorder this section.
  a.slotIndex = b.slotIndex;
  a.setPos({6, 3, 7});
  world.syncSpatialPosition(a);
  assert(a.slotIndex == initialSlot);
  assert(a.bucket->posXZ[b.slotIndex].x == 0);
  assert(world.entitiesIn(b.boundingBox()) == std::vector<MiniEntity *>{&b});
  assert(world.entitiesIn(a.boundingBox()) == std::vector<MiniEntity *>{&a});

  // Move during traversal into a hidden column. No stale hit in the old
  // section, no implicit visibility change and no double-counted type.
  const auto oldBox = a.boundingBox();
  world.spatial.setChunkVisibility(-2, 0, EntitySectionVisibility::Hidden);
  int visited = 0;
  assert(sim::visitEntitiesInFlags(world.spatial, oldBox, 0, [&](MiniEntity &e) {
    ++visited;
    world.moveEntity(e, {-23, -4, 0});
    return true;
  }));
  assert(visited == 1 && a.sectionKey == sectionPosKey(-2, -1, 0));
  assert(world.entitiesIn(oldBox).empty());
  assert(world.entitiesIn(a.boundingBox()).empty());
  assert(world.spatial.totalOfType(static_cast<std::uint16_t>(a.kind)) == 2);
  world.spatial.setChunkVisibility(-2, 0, EntitySectionVisibility::Ticking);
  assert(world.entitiesIn(a.boundingBox()) == std::vector<MiniEntity *>{&a});
  const auto below = a.sectionKey;
  world.moveEntity(a, {0, 17, 0});
  assert(world.spatial.getSection(below) == nullptr);
  assert(a.sectionKey == sectionPosKey(-2, 1, 0));
  world.moveEntity(a, {23, -13, 0});
  assert(a.bucket == b.bucket && a.slotIndex > b.slotIndex);
  assert(world.spatial.totalOfType(static_cast<std::uint16_t>(a.kind)) == 2);
}

void testMovePipeline() {
  MiniEntity body;
  struct Hooks {
    MiniEntity &body;
    Vec3 stuck{0.25, 0.05, 0.25};
    bool local = true;
    Vec3 limitPistonMovement(Vec3) { return {}; }
    Vec3 stuckMultiplier() const { return stuck; }
    void clearStuck() { stuck = {}; }
    Vec3 collide(Vec3 v) {
      body.events.push_back("collide");
      return Vec3{0, 0, v.z};
    }
    void beforeMove(Vec3, Vec3) { body.events.push_back("before"); }
    bool authoritative() const { return local; }
    void updateGround(bool ground, Vec3) {
      body.onGround = ground;
      body.events.push_back("ground");
    }
    void checkFallDamage(double) { body.events.push_back("fall"); }
    void afterCollision(bool hit, Vec3) {
      if (hit) {
        assert(body.onGround && body.deltaMovement.x == 0);
        body.deltaMovement.z = 6;
        body.events.push_back("land");
      }
    }
    float speedFactor() const { return 0.5f; }
  } hooks{body};
  body.horizontalCollision = true;
  body.deltaMovement = {2, -1, 3};
  sim::moveEntity(body, {1, 0, 0}, true, hooks);
  assert(body.events.empty() && body.horizontalCollision &&
         hooks.stuck.x == 0.25);
  body.noPhysics = true;
  sim::moveEntity(body, {1, 0, 0}, true, hooks);
  assert(body.position.x == 1 && !body.horizontalCollision &&
         body.events.empty());
  body.noPhysics = false;
  sim::moveEntity(body, {0, 0, 4}, false, hooks);
  assert(body.position.z == 1 && hooks.stuck.x == 0 &&
         body.deltaMovement.lengthSqr() == 0);
  body.events.clear();
  body.deltaMovement = {2, -1, 3};
  sim::moveEntity(body, body.deltaMovement, false, hooks);
  assert(body.horizontalCollision && body.verticalCollisionBelow);
  assert(body.position.z == 4 && body.deltaMovement.z == 3);
  assert((body.events == std::vector<std::string>{"collide", "before", "ground",
                                                  "fall", "land"}));
  hooks.local = false;
  body.deltaMovement = {1, 0, 0};
  sim::moveEntity(body, {1.0e-5, 0, 0}, false, hooks);
  assert(body.horizontalCollision && body.deltaMovement.x == 0.0);
  body.deltaMovement.x = 1;
  sim::moveEntity(body, {1.0e-5f, 0, 0}, false, hooks);
  assert(body.horizontalCollision && body.deltaMovement.x == 0.0);
  body.deltaMovement.x = 1;
  sim::moveEntity(body, {std::nextafter(double(1.0e-5f), 0.0), 0, 0}, false, hooks);
  assert(!body.horizontalCollision && body.deltaMovement.x == 0.5);
  assert(!sim::shouldMove({0.0004, 0, 0}, {0.0002, 0, 0}));
  assert(sim::shouldMove({0.0003, 0, 0}, {0.0002, 0, 0}));
  std::array<double, 3> pushes{0.5099900000001, 0, 0};
  std::int64_t tick = 7;
  assert(sim::pistonMovement({0.1, 0, 0}, 7, pushes, tick).x ==
         0.51 - 0.5099900000001);
  assert(body.onGround && body.verticalCollisionBelow);
}

} // namespace

int main() {
  testMovePipeline();
  testSectionTracking();
  testIndependentMotion();
  testItemMergeCapacityGate();
  testIndependentItemsAndTnt();
  testPureHelpersAndConstants();
  testIndependentExplosion();
  testPrimedTntEndToEnd();
  testItemEntityEndToEnd();
  testFallingBlockEndToEnd();
  testReviewRegressionInstantiationsAndBranches();
  std::cout << "standalone_simple_entities_test passed\n";
  return 0;
}
