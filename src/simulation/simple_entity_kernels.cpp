#include "tuff/simulation/simple_entity_kernels.hpp"

namespace tuff {

static_assert(kSimpleEntityGravity == 0.04);
static_assert(kSimpleEntityAirDrag == 0.98);
static_assert(kInfinitePickupDelay == 32767);
static_assert(kInfiniteItemAge == -32768);
static_assert(kItemDespawnAge == 6000);
static_assert(kFallingBlockOutOfBoundsMaxTime == 100);
static_assert(kFallingBlockMaxTime == 600);

static_assert(isItemStackMergable(false, 0, 0, 1, 64));
static_assert(!isItemStackMergable(true, 0, 0, 1, 64));
static_assert(!isItemStackMergable(false, kInfinitePickupDelay, 0, 1, 64));
static_assert(!isItemStackMergable(false, 0, kInfiniteItemAge, 1, 64));
static_assert(!isItemStackMergable(false, 0, kItemDespawnAge, 1, 64));
static_assert(!isItemStackMergable(false, 0, 0, 64, 64));

static_assert([]() constexpr {
  Vec3 dm{1.0, 0.02, -2.0};
  applyItemFluidMovement(dm, 0.99f);
  if (dm.x != 0.99f || dm.y != 0.02 + 5.0e-4f || dm.z != -1.98f)
    return false;
  Vec3 fastDm{1.0, 0.06, -2.0};
  applyItemFluidMovement(fastDm, 0.95f);
  return fastDm.x == 0.95f && fastDm.y == 0.06 && fastDm.z == -1.9f;
}());

int simpleEntityKernelsVersion() noexcept { return 1; }

} // namespace tuff
