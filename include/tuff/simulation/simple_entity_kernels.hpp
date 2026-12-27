#pragma once
// 存储无关的 MC Java 26.1 三个简单实体（PrimedTnt / ItemEntity / FallingBlockEntity）
// 共享步进内核（零 World / Entity / ItemStack / NBT 依赖）：
// 仅依赖基础几何、整格坐标、碰撞内核与方块只读定义，通过 Concept 约束的栈上局部 hook
// 结构体实现零虚调用、零堆分配、内联等价的步进逻辑。

#include "tuff/core/geometry.hpp"
#include "tuff/core/pos.hpp"
#include "tuff/simulation/collision_kernel.hpp"
#include "tuff/world/block/block.hpp"

#include <concepts>
#include <numbers>
#include <type_traits>
#include <utility>

namespace tuff {

inline constexpr double kSimpleEntityGravity = 0.04;
inline constexpr double kSimpleEntityAirDrag = 0.98;
inline constexpr int kInfinitePickupDelay = 32767;
inline constexpr int kInfiniteItemAge = -32768;
inline constexpr int kItemDespawnAge = 6000;
inline constexpr int kFallingBlockOutOfBoundsMaxTime = 100;
inline constexpr int kFallingBlockMaxTime = 600;

int simpleEntityKernelsVersion() noexcept;

template <class Random>
inline Vec3 initialItemMotion(Random &random) {
  return {random.nextDouble() * 0.2 - 0.1, 0.2,
          random.nextDouble() * 0.2 - 0.1};
}

inline constexpr void applyItemFluidMovement(Vec3 &deltaMovement,
                                             double multiplier) noexcept {
  deltaMovement.x *= multiplier;
  deltaMovement.y += deltaMovement.y < 0.06f ? 5.0e-4f : 0.0f;
  deltaMovement.z *= multiplier;
}

inline constexpr bool isItemStackMergable(bool removed, int pickupDelay,
                                          int age, int count,
                                          int maxStackSize) noexcept {
  return !removed && pickupDelay != kInfinitePickupDelay &&
         age != kInfiniteItemAge && age < kItemDespawnAge &&
         count < maxStackSize;
}

// Spawn and chain reaction use the caller's random source.
template <class Random>
Vec3 initialTntMotion(Random &random) {
  // PrimedTnt rounds the full turn and the upward impulse to float.
  // The random sample, angle and trigonometry stay in double precision.
  constexpr float fullTurn = static_cast<float>(std::numbers::pi * 2.0);
  const double angle = random.nextDouble() * fullTurn;
  return {-std::sin(angle) * 0.02, 0.2F, -std::cos(angle) * 0.02};
}

template <class Random>
int chainedTntFuse(Random &random, int fuse) {
  return random.nextInt(fuse / 4) + fuse / 8;
}

inline Vec3 tntExplosionCenter(Vec3 position, double height) {
  position.y += height * 0.0625;
  return position;
}

// Views borrow the host's storage. Only the host can mark synced fields and
// remove an entity from its spatial index after a successful transfer.
template <class Stack> struct ItemMergeView {
  Stack &stack;
  int &delay;
  int &age;
};

enum class MergeTarget { None, First, Second };

// The candidate's stack limit was already read for isItemStackMergable.
// Keep the counts local to this pair: even a partial merge changes them.
template <class Stack>
MergeTarget mergeItemStacks(ItemMergeView<Stack> first,
                            ItemMergeView<Stack> second, bool sameOwner,
                            int secondLimit) {
  const int a = first.stack.count, b = second.stack.count;
  if (!sameOwner || static_cast<long long>(a) + b > secondLimit ||
      !first.stack.isSameItemSameComponents(second.stack))
    return MergeTarget::None;
  const bool keepFirst = a > b;
  auto to = keepFirst ? first : second;
  auto from = keepFirst ? second : first;
  const int limit = keepFirst ? first.stack.maxStackSize() : secondLimit;
  const int moved = std::min(std::min(limit, 64) - to.stack.count,
                             from.stack.count);
  if (moved <= 0)
    return MergeTarget::None;
  to.stack.count += moved;
  from.stack.count -= moved;
  to.delay = std::max(to.delay, from.delay);
  to.age = std::min(to.age, from.age);
  return keepFirst ? MergeTarget::First : MergeTarget::Second;
}

template <class Stack>
MergeTarget mergeItemStacks(ItemMergeView<Stack> first,
                            ItemMergeView<Stack> second, bool sameOwner) {
  if (!sameOwner)
    return MergeTarget::None;
  return mergeItemStacks(first, second, true, second.stack.maxStackSize());
}

template <class Hooks>
concept PrimedTntStepHooks = requires(Hooks &hooks, const Vec3 moveVec) {
  hooks.handlePortal();
  { hooks.isNoGravity() } -> std::convertible_to<bool>;
  { hooks.deltaMovement() } -> std::same_as<Vec3 &>;
  hooks.move(moveVec);
  hooks.applyEffectsFromBlocks();
  { hooks.isOnGround() } -> std::convertible_to<bool>;
  { hooks.decrementFuse() } -> std::convertible_to<int>;
  hooks.discard();
  hooks.explode();
  hooks.updateFluidInteraction();
};

template <class Hooks>
  requires PrimedTntStepHooks<std::remove_reference_t<Hooks>>
inline void stepPrimedTnt(Hooks &&hooks) {
  hooks.handlePortal();
  if (!hooks.isNoGravity())
    hooks.deltaMovement().y -= kSimpleEntityGravity;
  const Vec3 moveVec = hooks.deltaMovement();
  hooks.move(moveVec);
  hooks.applyEffectsFromBlocks();
  Vec3 &dm = hooks.deltaMovement();
  dm = dm * kSimpleEntityAirDrag;
  if (hooks.isOnGround())
    dm = dm.multiply(0.7, -0.5, 0.7);
  const int remainingFuse = hooks.decrementFuse();
  if (remainingFuse <= 0) {
    hooks.discard();
    hooks.explode();
  } else {
    hooks.updateFluidInteraction();
  }
}

// Hosts report the actual depth at the feet. ItemEntity owns the threshold,
// water priority, and the distinction between fluid motion and gravity.
struct FluidDepths {
  double water = 0.0;
  double lava = 0.0;
};

template <class Hooks>
concept ItemEntityStepHooks = requires(Hooks &hooks, const Vec3 vecArg) {
  { hooks.isItemEmpty() } -> std::convertible_to<bool>;
  hooks.discard();
  hooks.baseTick();
  { hooks.isRemoved() } -> std::convertible_to<bool>;
  { hooks.pickupDelay() } -> std::same_as<int &>;
  { hooks.captureOldPosition() } -> std::convertible_to<Vec3>;
  { hooks.fluidDepths() } -> std::same_as<FluidDepths>;
  { hooks.isNoGravity() } -> std::convertible_to<bool>;
  { hooks.deltaMovement() } -> std::same_as<Vec3 &>;
  { hooks.refreshNoPhysics() } -> std::convertible_to<bool>;
  hooks.pushOutOfBlocks();
  { hooks.isOnGround() } -> std::convertible_to<bool>;
  { hooks.tickCount() } -> std::convertible_to<int>;
  { hooks.entityId() } -> std::convertible_to<int>;
  hooks.applyEffectsFromBlocksForLastMovements();
  hooks.move(vecArg);
  { hooks.position() } -> std::convertible_to<Vec3>;
  hooks.onPositionMoved(vecArg);
  hooks.applyEffectsFromBlocks();
  { hooks.groundFriction() } -> std::convertible_to<double>;
  { hooks.isMergable() } -> std::convertible_to<bool>;
  hooks.mergeWithNeighbours();
  { hooks.age() } -> std::same_as<int &>;
  hooks.updateFluidInteraction();
};

template <class Hooks>
  requires ItemEntityStepHooks<std::remove_reference_t<Hooks>>
inline void stepItemEntity(Hooks &&hooks) {
  if (hooks.isItemEmpty()) {
    hooks.discard();
    return;
  }
  hooks.baseTick();
  if (hooks.isRemoved())
    return;
  int &delay = hooks.pickupDelay();
  if (delay > 0 && delay != kInfinitePickupDelay)
    --delay;
  const Vec3 oldPos = hooks.captureOldPosition();
  const FluidDepths depths = hooks.fluidDepths();
  if (depths.water > 0.1f)
    applyItemFluidMovement(hooks.deltaMovement(), 0.99f);
  else if (depths.lava > 0.1f)
    applyItemFluidMovement(hooks.deltaMovement(), 0.95f);
  else if (!hooks.isNoGravity())
    hooks.deltaMovement().y -= kSimpleEntityGravity;
  if (hooks.isRemoved())
    return;
  if (hooks.refreshNoPhysics())
    hooks.pushOutOfBlocks();
  if (hooks.isOnGround() &&
      !(hooks.deltaMovement().horizontalDistanceSqr() > 1.0e-5f) &&
      (hooks.tickCount() + hooks.entityId()) % 4 != 0) {
    hooks.applyEffectsFromBlocksForLastMovements();
  } else {
    const Vec3 moveVec = hooks.deltaMovement();
    hooks.move(moveVec);
    const Vec3 pos = hooks.position();
    if (pos.x != oldPos.x || pos.y != oldPos.y || pos.z != oldPos.z)
      hooks.onPositionMoved(pos);
    hooks.applyEffectsFromBlocks();
    if (hooks.isRemoved())
      return;
    // ItemEntity rounds horizontal friction to float. Vertical drag stays double.
    float friction = 0.98f;
    if (hooks.isOnGround())
      friction *= static_cast<float>(hooks.groundFriction());
    Vec3 &dm = hooks.deltaMovement();
    dm = dm.multiply(friction, kSimpleEntityAirDrag, friction);
    if (hooks.isOnGround() && dm.y < 0.0)
      dm.y *= -0.5;
  }
  const Vec3 curPos = hooks.position();
  const bool movedBlock =
      collisionFloorToInt(oldPos.x) != collisionFloorToInt(curPos.x) ||
      collisionFloorToInt(oldPos.y) != collisionFloorToInt(curPos.y) ||
      collisionFloorToInt(oldPos.z) != collisionFloorToInt(curPos.z);
  const int rate = movedBlock ? 2 : 40;
  if (hooks.tickCount() % rate == 0 && hooks.isMergable())
    hooks.mergeWithNeighbours();
  int &itemAge = hooks.age();
  if (itemAge != kInfiniteItemAge)
    ++itemAge;
  hooks.updateFluidInteraction();
  if (itemAge >= kItemDespawnAge)
    hooks.discard();
}

template <class Hooks>
concept FallingBlockStepHooks =
    requires(Hooks &hooks, const Vec3 moveVec, Pos &mutPos, const Pos pos,
             const BlockState &current, const bool stuckInWater) {
      { hooks.isBlockStateAir() } -> std::convertible_to<bool>;
      hooks.discard();
      hooks.handlePortal();
      { hooks.incrementTime() } -> std::convertible_to<int>;
      { hooks.isNoGravity() } -> std::convertible_to<bool>;
      { hooks.deltaMovement() } -> std::same_as<Vec3 &>;
      hooks.move(moveVec);
      hooks.applyEffectsFromBlocks();
      { hooks.skipLanding() } -> std::convertible_to<bool>;
      { hooks.position() } -> std::convertible_to<Vec3>;
      { hooks.checkConcreteWaterContact(mutPos) } -> std::convertible_to<bool>;
      { hooks.isOnGround() } -> std::convertible_to<bool>;
      { hooks.minY() } -> std::convertible_to<int>;
      { hooks.maxY() } -> std::convertible_to<int>;
      hooks.dropIfAllowed();
      { hooks.getBlock(pos) } -> std::convertible_to<BlockState>;
      { hooks.isCancelDrop() } -> std::convertible_to<bool>;
      {
        hooks.canPlaceAt(pos, current, stuckInWater)
      } -> std::convertible_to<bool>;
      { hooks.placeLandedBlock(pos, current) } -> std::convertible_to<bool>;
      hooks.onLanded(pos, current);
      { hooks.shouldDropItem() } -> std::convertible_to<bool>;
      hooks.onBrokenAfterFall(pos);
      hooks.dropItemNow();
      hooks.onCancelDropBeforeDiscard(pos);
    };

template <class Hooks>
  requires FallingBlockStepHooks<std::remove_reference_t<Hooks>>
inline void stepFallingBlock(Hooks &&hooks) {
  if (hooks.isBlockStateAir()) {
    hooks.discard();
    return;
  }
  const int age = hooks.incrementTime();
  if (!hooks.isNoGravity())
    hooks.deltaMovement().y -= kSimpleEntityGravity;
  const Vec3 moveVec = hooks.deltaMovement();
  hooks.move(moveVec);
  hooks.applyEffectsFromBlocks();
  hooks.handlePortal();
  if (hooks.skipLanding()) {
    hooks.deltaMovement() = hooks.deltaMovement() * kSimpleEntityAirDrag;
    return;
  }
  const Vec3 curPos = hooks.position();
  Pos pos{collisionFloorToInt(curPos.x), collisionFloorToInt(curPos.y),
          collisionFloorToInt(curPos.z)};
  const bool stuckInWater = hooks.checkConcreteWaterContact(pos);
  const Pos landPos = pos;
  if (!hooks.isOnGround() && !stuckInWater) {
    if ((age > kFallingBlockOutOfBoundsMaxTime &&
         (landPos.y <= hooks.minY() || landPos.y >= hooks.maxY())) ||
        age > kFallingBlockMaxTime) {
      hooks.dropIfAllowed();
      hooks.discard();
    }
  } else {
    const BlockState current = hooks.getBlock(landPos);
    Vec3 &dm = hooks.deltaMovement();
    dm = dm.multiply(0.7, -0.5, 0.7);
    if (!current.is(Blocks::MOVING_PISTON)) {
      if (!hooks.isCancelDrop()) {
        if (hooks.canPlaceAt(landPos, current, stuckInWater)) {
          if (hooks.placeLandedBlock(landPos, current)) {
            hooks.discard();
            hooks.onLanded(landPos, current);
          } else if (hooks.shouldDropItem()) {
            hooks.discard();
            hooks.onBrokenAfterFall(landPos);
            hooks.dropItemNow();
          }
        } else {
          hooks.discard();
          if (hooks.shouldDropItem()) {
            hooks.onBrokenAfterFall(landPos);
            hooks.dropItemNow();
          }
        }
      } else {
        hooks.onCancelDropBeforeDiscard(landPos);
        hooks.discard();
        hooks.onBrokenAfterFall(landPos);
      }
    }
  }
  Vec3 &dmEnd = hooks.deltaMovement();
  dmEnd = dmEnd * kSimpleEntityAirDrag;
}

} // namespace tuff
