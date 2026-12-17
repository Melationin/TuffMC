#pragma once
// Unified container simulation pack (zero World / Entity / BlockEntity /
// tuff_core dependencies): registers StorageBlocks (Chest, TrappedChest,
// CopperChests, Barrel, ShulkerBox, Composter), Hopper, Dispenser/Dropper,
// Crafter, and Furnace/BlastFurnace/Smoker.
#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/containers/crafter_core.hpp"
#include "tuff/simulation/containers/dispenser_core.hpp"
#include "tuff/simulation/containers/furnace_core.hpp"
#include "tuff/simulation/containers/hopper_core.hpp"
#include "tuff/simulation/containers/storage_blocks_core.hpp"

namespace tuff::sim {

template <typename W, typename Traits = ContainerWorldTraits<W>>
inline void registerContainerPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::AllowOverride) {
  registerStorageBlocksPack<W, Traits>(table, mode);
  registerHopperBlockPack<W, Traits>(table, mode);
  registerDispenserDropperPack<W, Traits>(table, mode);
  registerCrafterBlockPack<W, Traits>(table, mode);
  registerFurnaceBlockPack<W, Traits>(table, mode);
}

} // namespace tuff::sim
