// No World, FixedGridWorld or game entity headers. Link only the kernels.
#include "tuff/simulation/fluid_env_pack.hpp"
#include "tuff/simulation/scheduled_dispatch.hpp"

#include <cassert>
#include <unordered_map>
#include <vector>

using namespace tuff;

namespace {
struct SparseHost {
  std::unordered_map<Pos, BlockState, PosHash> cells;
  struct Random {
    int nextInt(int) { return 0; }
  } random;
  struct Rules {
    bool waterSourceConversion = true;
    bool lavaSourceConversion = false;
  } rules;
  int fluidTicks = 0, blockTicks = 0, fizz = 0, drops = 0;
  BlockState getBlock(Pos p) const {
    auto it = cells.find(p);
    return it == cells.end() ? Blocks::AIR.defaultState() : it->second;
  }
  bool setBlock(Pos p, BlockState state, int) {
    if (getBlock(p) == state)
      return false;
    cells.insert_or_assign(p, state);
    return true;
  }
  void scheduleTick(Pos, BlockRef, int) { ++blockTicks; }
  void scheduleFluidTick(Pos, FluidRef, int) { ++fluidTicks; }
  void levelEvent(int id, Pos, int) {
    assert(id == fluid_sim::kLevelEventLavaFizz);
    ++fizz;
  }
  void dropBlockLoot(Pos, BlockState) { ++drops; }
};

void testLiquidDispatch() {
  SparseHost host;
  BlockBehaviourTable<SparseHost> table;
  fluid_env_sim::registerLiquidBlocks(table);
  table.finalize();
  const Pos p{0, 1, 0}, below{0, 0, 0};
  const auto water = Blocks::WATER.defaultState();
  host.setBlock(p, water, 3);
  host.setBlock(below, Blocks::SOUL_SAND.defaultState(), 3);
  table.onPlace(host, p, water, Blocks::AIR.defaultState(), false);
  assert(host.fluidTicks == 1 && host.blockTicks == 1);
  auto due = [&](const BlockState &state) { table.tick(host, p, state); };
  assert(!sim::dispatchBlockTick(host, p, &Blocks::LAVA, due));
  assert(sim::dispatchBlockTick(host, p, &Blocks::WATER, due));
  assert(host.getBlock(p).is(Blocks::BUBBLE_COLUMN));
  assert(host.getBlock(p).getView("drag") == "false");

  host.setBlock(p, water, 3);
  host.setBlock(below, Blocks::TORCH.defaultState(), 3);
  bool matched = false;
  auto trace = [&](bool match) { matched = match; };
  auto run = [&](const BlockState &state, const FluidState &fluid) {
    fluid_sim::fluidTickT(host, p, state, fluid);
  };
  assert(!sim::dispatchFluidTick(host, p, &Fluids::flowingWater(), trace, run));
  assert(!matched && host.getBlock(below).is(Blocks::TORCH));
  assert(sim::dispatchFluidTick(host, p, &Fluids::water(), trace, run));
  assert(matched && host.getBlock(below).is(Blocks::WATER) && host.drops == 1);
  assert(!sim::dispatchFluidTick(host, {4, 2, 0}, &Fluids::empty(), trace, run));
  assert(matched);

  const auto lava = Blocks::LAVA.defaultState();
  host.setBlock(p, lava, 3);
  host.setBlock({1, 1, 0}, water, 3);
  table.neighborChanged(host, p, lava, Blocks::WATER, false);
  assert(host.getBlock(p).is(Blocks::OBSIDIAN) && host.fizz == 1);

  const auto slab = Blocks::OAK_SLAB.defaultState();
  host.setBlock(p, slab, 3);
  assert(fluid_sim::placeLiquidT(host, p, slab, fluidStateOf(water)));
  assert(waterloggedOf(host.getBlock(p)) && host.fluidTicks == 2);
  host.setBlock(p, water.with("level", "2"), 3);
  host.setBlock({-1, 1, 0}, water, 3);
  host.setBlock(below, Blocks::STONE.defaultState(), 3);
  auto next = [&] {
    return fluid_sim::fluidNewLiquidT(host, p, host.getBlock(p), Fluids::flowingWater());
  };
  assert(next().isSource());
  host.rules.waterSourceConversion = false;
  assert(!next().isSource());
}
} // namespace

int main() {
  testLiquidDispatch();
}
