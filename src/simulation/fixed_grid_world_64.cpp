#include "tuff/simulation/fixed_grid_world.hpp"
#include "tuff/simulation/standard_blocks_pack.hpp"

namespace tuff {

template class FixedGridWorld<64, 64>;

template void registerStandardBlocksPack<FixedGridWorld<64, 64>>(
    BlockBehaviourTable<FixedGridWorld<64, 64>> &);

} // namespace tuff
