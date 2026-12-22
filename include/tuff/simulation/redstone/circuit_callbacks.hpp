#pragma once

#include "tuff/simulation/block_behaviour_table.hpp"
#include "tuff/simulation/redstone/controls_core.hpp"
#include "tuff/simulation/redstone/diode_core.hpp"
#include "tuff/simulation/redstone/torch_core.hpp"
#include "tuff/simulation/redstone/wire_core.hpp"

namespace tuff::redstone_sim {

// Only write callbacks owned by this family. Native tick callbacks include
// Random&, while host tables leave random state with the host.
template <class W, class... Args>
bool bindCircuit(const Block &block, BlockUpdateCallbacks<W, Args...> &b,
                 BlockSignalCallbacks<W> &s) {
  if (&block == &Blocks::REDSTONE_WIRE) {
    b.onPlace = &redstoneWireOnPlaceT<W>;
    b.affectNeighborsAfterRemoval = &redstoneWireAffectRemovalT<W>;
    b.neighborChanged = &redstoneWireNeighborChangedT<W>;
    b.updateShape = &redstoneWireUpdateShapeT<W>;
    b.updateIndirectNeighbourShapes = &redstoneUpdateIndirectNeighbourShapesT<W>;
    s.isSignalSource = &redstoneWireIsSignalSourceT<W>;
    s.getSignal = s.getDirectSignal = &redstoneWireGetSignalT<W>;
  } else if (&block == &Blocks::REDSTONE_TORCH ||
             &block == &Blocks::REDSTONE_WALL_TORCH) {
    const bool wall = &block == &Blocks::REDSTONE_WALL_TORCH;
    b.onPlace = &redstoneTorchOnPlaceT<W>;
    b.affectNeighborsAfterRemoval = &redstoneTorchAffectRemovalT<W>;
    b.neighborChanged = &redstoneTorchNeighborChangedT<W>;
    b.updateShape = wall ? &redstoneWallTorchUpdateShapeT<W>
                         : &redstoneTorchUpdateShapeT<W>;
    b.tick = [](W &w, Pos p, const BlockState &state, Args...) {
      redstoneTorchTickT(w, p, state);
    };
    s.isSignalSource = &redstoneTorchIsSignalSourceT<W>;
    s.getSignal = wall ? &redstoneWallTorchGetSignalT<W>
                       : &redstoneTorchGetSignalT<W>;
    s.getDirectSignal = wall ? &redstoneWallTorchGetDirectSignalT<W>
                             : &redstoneTorchGetDirectSignalT<W>;
  } else if (&block == &Blocks::REPEATER) {
    b.onPlace = &repeaterOnPlaceT<W>;
    b.affectNeighborsAfterRemoval = &repeaterAffectRemovalT<W>;
    b.neighborChanged = &repeaterNeighborChangedT<W>;
    b.updateShape = &repeaterUpdateShapeT<W>;
    b.tick = [](W &w, Pos p, const BlockState &state, Args...) {
      repeaterTickT(w, p, state);
    };
    s.isSignalSource = &diodeIsSignalSourceT<W>;
    s.getSignal = s.getDirectSignal = &repeaterGetSignalT<W>;
  } else if (&block == &Blocks::COMPARATOR) {
    b.onPlace = &comparatorOnPlaceT<W>;
    b.affectNeighborsAfterRemoval = &comparatorAffectRemovalT<W>;
    b.neighborChanged = &comparatorNeighborChangedT<W>;
    b.updateShape = &comparatorUpdateShapeT<W>;
    b.tick = [](W &w, Pos p, const BlockState &state, Args...) {
      comparatorTickT(w, p, state);
    };
    s.isSignalSource = &diodeIsSignalSourceT<W>;
    s.getSignal = s.getDirectSignal = &comparatorGetSignalT<W>;
  } else {
    return false;
  }
  return true;
}

template <class W, class... Args>
bool bindControl(const Block &block, BlockUpdateCallbacks<W, Args...> &b,
                 BlockSignalCallbacks<W> &s) {
  if (&block == &Blocks::LEVER || block.isButton()) {
    if (&block == &Blocks::LEVER) {
      b.affectNeighborsAfterRemoval = &leverAffectRemovalT<W>;
      b.updateShape = &leverUpdateShapeT<W>;
    } else {
      b.affectNeighborsAfterRemoval = &buttonAffectRemovalT<W>;
      b.updateShape = &buttonUpdateShapeT<W>;
      b.tick = [](W &w, Pos p, const BlockState &state, Args...) {
        buttonTickT(w, p, state);
      };
    }
    s.getSignal = &poweredFullSignalT<W>;
    s.getDirectSignal = &faceAttachedGetDirectSignalT<W>;
  } else if (block.isPressurePlate()) {
    b.affectNeighborsAfterRemoval = &pressurePlateAffectRemovalT<W>;
    b.updateShape = &pressurePlateUpdateShapeT<W>;
    b.tick = [](W &w, Pos p, const BlockState &state, Args...) {
      pressurePlateTickT(w, p, state);
    };
    s.getSignal = &pressurePlateGetSignalT<W>;
    s.getDirectSignal = &pressurePlateGetDirectSignalT<W>;
  } else if (&block == &Blocks::TARGET || &block == &Blocks::DAYLIGHT_DETECTOR) {
    if (&block == &Blocks::TARGET) {
      b.onPlace = &targetOnPlaceT<W>;
      b.tick = [](W &w, Pos p, const BlockState &state, Args...) {
        targetTickT(w, p, state);
      };
    }
    s.getSignal = &powerPropertyGetSignalT<W>;
  } else {
    return false;
  }
  s.isSignalSource = &alwaysSignalSourceT<W>;
  return true;
}

template <class W>
void registerCircuitPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::Strict) {
  for (const Block *block : {&Blocks::REDSTONE_WIRE, &Blocks::REDSTONE_TORCH,
                             &Blocks::REDSTONE_WALL_TORCH, &Blocks::REPEATER,
                             &Blocks::COMPARATOR}) {
    auto entry = table.callbacksForRegistration(*block, mode);
    bindCircuit(*block, entry, entry);
    table.registerBlock(*block, entry, mode);
  }
}

template <class W>
void registerControlPack(
    BlockBehaviourTable<W> &table,
    BehaviourRegistrationMode mode = BehaviourRegistrationMode::Strict) {
  forEachRegisteredBlock([&](const Block &block) {
    auto entry = table.callbacksForRegistration(block, mode);
    if (bindControl(block, entry, entry))
      table.registerBlock(block, entry, mode);
  });
}

} // namespace tuff::redstone_sim
