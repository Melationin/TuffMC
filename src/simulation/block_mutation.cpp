#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/block_mutation.hpp"

namespace tuff {

static_assert(BlockUpdateFlags::kNeighbors == 1);
static_assert(BlockUpdateFlags::kClients == 2);
static_assert(BlockUpdateFlags::kInvisible == 4);
static_assert(BlockUpdateFlags::kImmediate == 8);
static_assert(BlockUpdateFlags::kKnownShape == 16);
static_assert(BlockUpdateFlags::kSuppressDrops == 32);
static_assert(BlockUpdateFlags::kMovedByPiston == 64);
static_assert(BlockUpdateFlags::kSkipShapeUpdateOnWire == 128);
static_assert(BlockUpdateFlags::kSkipBlockEntitySideEffects == 256);
static_assert(BlockUpdateFlags::kSkipOnPlace == 512);
static_assert(BlockUpdateFlags::kNone == 4);
static_assert(BlockUpdateFlags::kAll == 3);
static_assert(BlockUpdateFlags::kAllImmediate == 11);
static_assert(BlockUpdateFlags::kShapeCascadeMask == ~33);

static_assert(sizeof(BehaviourSupport) == 1);
static_assert(sizeof(BehaviourRegistrationMode) == 1);
static_assert(sizeof(UnavailableBehaviourPolicy) == 1);

int normalizeShapeCascadeFlags(int flags) noexcept {
  return flags & BlockUpdateFlags::kShapeCascadeMask;
}

const char *behaviourSupportName(BehaviourSupport support) noexcept {
  switch (support) {
  case BehaviourSupport::Unavailable:
    return "unavailable";
  case BehaviourSupport::NoOverride:
    return "no_override";
  case BehaviourSupport::Implemented:
    return "implemented";
  }
  return "unavailable";
}

} // namespace tuff
