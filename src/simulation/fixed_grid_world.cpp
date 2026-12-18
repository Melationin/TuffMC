#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/redstone_core_pack.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"

namespace tuff {

static_assert(redstone_core::RedstoneCoreWorld<FixedGridWorld<16, 16>>);
static_assert(sizeof(GridTraceEntry) > 0);
static_assert(requires(BlockBehaviourTable<FixedGridWorld<16, 16>> &table) {
  redstone_core::registerRedstoneCorePack(table);
});

int fixedGridWorldApiVersion() noexcept { return 1; }

template class FixedGridWorld<32, 32>;
template class FixedGridWorld<64, 64>;

template void registerStandardBlocksPack<FixedGridWorld<32, 32>>(
    BlockBehaviourTable<FixedGridWorld<32, 32>> &);
template void registerStandardBlocksPack<FixedGridWorld<64, 64>>(
    BlockBehaviourTable<FixedGridWorld<64, 64>> &);

} // namespace tuff
